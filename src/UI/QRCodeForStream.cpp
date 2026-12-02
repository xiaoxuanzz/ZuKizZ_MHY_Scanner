#include "QRCodeForStream.h"

#include <string>
#include <string_view>
#include <thread>
#include <chrono>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "QRScanner.h"
#include "MhyApi.hpp"
#include "AppLog.hpp"


namespace
{
    /// 识别器槽位数 = QThreadPool 线程数（threadNumber == 3）。
    /// 每槽一个 QRScanner 实例，互不共享 → 天然线程安全，也不必牺牲并行度；
    /// 同一槽被两个任务同时取到时由该槽的锁串行化。
    constexpr std::size_t kScannerSlotCount = 3;

    /// 一个识别器槽位：实例 + 保护它的锁。
    ///
    /// WeChatQRCode 内部维护 DNN 推理状态（含 zxing Ref<>/ArrayRef<> 引用计数对象），
    /// 不是线程安全的：同一实例被两个任务并发调用就是数据竞争，
    /// 轻则识别率掉到 0，重则在引用计数析构链里崩（minidump 里那条栈）。
    struct QrScannerSlot
    {
        std::shared_ptr<QRScanner> scanner;
        std::shared_ptr<std::mutex> mtx;
    };

    /// 进程内共享的槽位表：只造一次，之后每轮复用。
    ///
    /// 这里替代了原来 lambda 里的 `thread_local QRScanner qrScanners;`。
    /// TLS 的两个问题都在「时机」上：
    ///   1) 构造发生在第一个 worker 首次跑到这里时，模型加载（4 个文件）的
    ///      耗时被记进了首帧延迟；失败重试的时机也不可控；
    ///   2) 析构点绑在「线程退出」，而 QThread::terminate / TerminateThread 时
    ///      thread_local 的析构永不执行 —— 模型对象就地泄漏，
    ///      线程池重建又是一份新的，反复叠加。
    /// 改成显式持有后生命周期可控，且实例在进程内唯一一份，与线程数解耦。
    std::vector<std::shared_ptr<QrScannerSlot>> scannerSlots()
    {
        static const std::vector<std::shared_ptr<QrScannerSlot>> slotTable = [] {
            std::vector<std::shared_ptr<QrScannerSlot>> v;
            v.reserve(kScannerSlotCount);
            for (std::size_t i = 0; i < kScannerSlotCount; ++i)
            {
                auto slot = std::make_shared<QrScannerSlot>();
                slot->scanner = std::make_shared<QRScanner>();
                slot->mtx = std::make_shared<std::mutex>();
                v.push_back(std::move(slot));
            }
            return v;
        }();
        // 返回拷贝：每次只是 3 个 shared_ptr，代价可忽略，但让调用方可以
        // 直接按值捕获进 lambda（引用捕获静态对象同样安全，只是不够显眼）。
        return slotTable;
    }

    /// 在共享槽位表里取一个识别器做一次解码，返回解出的字符串（失败为空）。
    ///
    /// 取槽策略：先 try_lock 找一个空闲槽，全忙就退化为等 0 号槽。
    /// 这样 3 个 worker 各自拿各自实例，并行度不被锁吃掉；
    /// 万一撞车（同一槽被两个任务同时要）也只是串行一次识别，不会并发进
    /// 同一个 WeChatQRCode。锁覆盖到 decodeSingle 返回为止，
    /// 离开函数即释放 —— 绝不把锁带出去做网络请求。
    std::string decodeWithSharedScanner(
        const std::vector<std::shared_ptr<QrScannerSlot>>& slotTable,
        const cv::Mat& img)
    {
        if (slotTable.empty() || !slotTable.front() || !slotTable.front()->scanner)
        {
            // 槽位表异常（理论上不可达）：宁可不识别，也不要在这里抛异常。
            APPLOG_ERROR("QRStream: scanner slot table is empty");
            return {};
        }

        QrScannerSlot* chosen = nullptr;
        std::unique_lock<std::mutex> lk;
        for (const auto& s : slotTable)
        {
            if (!s || !s->mtx) continue;
            if (s->mtx->try_lock())
            {
                lk = std::unique_lock<std::mutex>(*s->mtx, std::adopt_lock);
                chosen = s.get();
                break;
            }
        }
        if (chosen == nullptr)
        {
            chosen = slotTable.front().get();
            lk = std::unique_lock<std::mutex>(*chosen->mtx);
        }

        std::string str;
        chosen->scanner->decodeSingle(img, str);
        return str;
    }
}


QRCodeForStream::QRCodeForStream(QObject* parent) :
    QThread(parent),
    pAvdictionary(nullptr),
    pAVFormatContext(nullptr),
    pSwsContext(nullptr),
    pAVFrame(nullptr),
    pAVPacket(nullptr),
    pAVCodecContext(nullptr),
    m_stop(false),
    servertype(ServerType::Official)

{
    av_log_set_level(AV_LOG_FATAL);
    m_config = &(ConfigDate::getInstance());
}

QRCodeForStream::~QRCodeForStream()
{
    if (!this->isInterruptionRequested())
    {
        m_stop.store(false);
    }
    this->requestInterruption();

    // 有超时的等待。原来是无参 wait()，遇到 B 站断流时
    // av_read_frame 会阻塞很久，UI 线程跟着冻住 → 表现为卡死。
    if (!this->wait(kThreadJoinMs))
    {
        // QThread::terminate = TerminateThread：栈展开全跳过，worker 仍持有 this 与
        // thread_local QRScanner，对象随后析构就是标准 UAF。
        // 宁可让这个线程活到进程退出（OS 回收），也不撕裂它。
        APPLOG_ERROR("QRStream: decode thread did not exit in time; leaving it to process teardown");
    }

    // 必须在这里把线程池排空 —— 这是 minidump 里那条 UAF 的正解。
    //
    // run() 结束时用的是 waitForDone(kPoolDrainMs) 带超时版本，超时就置
    // m_pendingAvRelease 把释放推到下一轮。但「下一轮」可能永远不来（用户关窗口）。
    // 而 C++ 的成员析构是逆序的：m_ticketMtx / m_stop / m_abort 都在 threadPool
    // 之后声明，于是先于 threadPool 被销毁。池里还活着的 worker 一旦去读
    // m_ticketMtx 或 m_stop，读到的是已经析构的内存 —— 这正是
    // 0xC0000005 (READ at 0x48) 那两次崩溃的形状。
    //
    // 先等线程池排空再让成员析构，窗口就关上了。这里再等一轮 kPoolDrainMs，
    // 因为 run() 那次可能已经把超时用掉了。
    if (!threadPool.waitForDone(kPoolDrainMs))
    {
        // 仍然没排空：唯一安全的做法是不再释放任何 worker 可能碰的资源。
        // QThreadPool 的析构会等所有任务结束（Qt 语义），所以真正的保护是
        // 下面这句「不要去碰已被 worker 引用的成员」——目前 worker 只通过
        // this 访问成员，无法在析构期切断，只能靠这里尽力等待并记录。
        APPLOG_ERROR("QRStream: decode pool still busy at destruction; members may be touched by workers");
    }
}

void QRCodeForStream::setLoginInfo(const std::string_view uid, const std::string_view gameToken)
{
    this->uid = uid;
    this->gameToken = gameToken;
}

void QRCodeForStream::setLoginInfo(const std::string_view uid, const std::string_view gameToken, const std::string& name)
{
    this->uid = uid;
    this->gameToken = gameToken;
    this->m_name = name;
}

void QRCodeForStream::setLoginInfo1(const std::string_view uid, const std::string_view stoken, const std::string_view mid)
{
    this->uid = uid;
    this->gameToken = stoken;
    this->mid = mid;
}

void QRCodeForStream::setServerType(const ServerType servertype)
{
    this->servertype = servertype;
}

void QRCodeForStream::LoginOfficial()
{
    // 识别器槽位表在本轮开始时取一次，按值捕获进每个识别任务。
    // 放在循环外：每帧都去取一遍没有意义，shared_ptr 拷贝也是浪费。
    const auto scannerSlotList = scannerSlots();
    while (m_stop.load() && !isInterruptionRequested())
    {
        if (av_read_frame(pAVFormatContext, pAVPacket) < 0)
        {
            ret = ScanRet::LIVESTOP;
            break;
        }
        if (pAVPacket->stream_index != videoStreamIndex)
        {
            continue;
        }
        avcodec_send_packet(pAVCodecContext, pAVPacket);
        if (pAVFrame == nullptr)
        {
            std::cerr << "Error allocating frame" << std::endl;
            ret = ScanRet::LIVESTOP;
            break;
        }
        while (avcodec_receive_frame(pAVCodecContext, pAVFrame) == 0)
        {
            // —— 抽帧：只把每 frameStep 帧中的 1 帧送进识别 ——
            // 逐帧全送会让 tryStart 长期排队，池满后整帧被丢弃，
            // 实际送检率和延迟都不稳定。抽帧后每张都能立刻开算。
            const bool needDecodeThisFrame = (frameCount++ % frameStep) == 0;
            if (!m_firstFrameLogged)
            {
                m_firstFrameLogged = true;
                m_firstFrameAt = std::chrono::steady_clock::now();
                APPLOG_INFO("QRStream: first decoded frame arrived");
                Q_EMIT statusText("已连上直播流，开始识别二维码…");
            }
            if (!needDecodeThisFrame)
            {
                av_frame_unref(pAVFrame);
                continue;
            }
            cv::Mat img(videoStreamHeight, videoStreamWidth, CV_8UC3);
            uint8_t* dstData[1] = { img.data };
            const int dstLinesize[1] = { static_cast<int>(img.step) };
            sws_scale(pSwsContext, pAVFrame->data, pAVFrame->linesize, 0, pAVFrame->height,
                      dstData, dstLinesize);
#ifndef SHOW
            cv::imshow("Video_Stream", img);
            cv::waitKey(1);
#endif
            threadPool.tryStart([this, img = std::move(img), scannerSlotList]() {
                // 原来这里是 [&] + thread_local QRScanner。两个问题叠在一起：
                //   [&] 会把栈上的 img 按引用带进线程池任务，而任务真正执行时
                //   这一帧的栈早已出栈 → 悬空引用，UAF 的另一条入口；
                //   thread_local 的析构点绑在「线程退出」，QThread::terminate 杀线程时
                //   它永不执行 —— 模型对象就地泄漏，线程池重建又是一份新的，反复叠加。
                // 改成按值捕获：this 捕指针（成员访问靠它），img 按值搬走，
                // 识别器槽位表按值拷几个 shared_ptr（生命周期可控、与线程数解耦）。
                std::string str = decodeWithSharedScanner(scannerSlotList, img);
                std::string ticket;
                if (!parseOfficialQRCode(str, ticket))
                {
                    return;
                }
                // 已经处理过一轮的票不再重复触发（取消/超时/已提交），
                // 否则取消后同一张码每秒重新弹一次确认框。
                if (isRejectedTicket(ticket))
                {
                    return;
                }
                // 等待确认期间不处理新票据：既不换票也不覆盖 lastQrCode。
                // 超时自动放开，理由见 clearWaitingConfirm 的注释。
                if (m_waitingConfirm.load() && !expireWaitingConfirmIfStale())
                {
                    return;
                }
                if (isSameLastTicket(ticket))
                {
                    return;
                }
                // 判死的票（-106 过期 / -107 已使用）不再重投。
                // 这一条是 1.0.7 最致命的缺口：以前失败分支不写任何状态就返回，
                // 同一张已经被服务端消费掉的票会被逐帧重新投出去，永远停不下来。
                if (isDeadTicket(ticket))
                {
                    return;
                }
                // 占位：锁内只判断「有没有票在飞」，网络 IO 一律在锁外做。
                // 原来是持 mtx 做换票（上限 6s），auto_login=1 时还要在锁内
                // 串 scan+confirm（上限 18s），期间所有 worker 的 try_lock 全失败
                // → 整帧丢弃，并行度归零，用户看到的是「卡住不动」。
                if (!tryBeginInflight(ticket))
                {
                    return;
                }
                if (!m_stop.load())
                {
                    endInflight();
                    return;
                }
                Q_EMIT statusText("识别到二维码，正在换取登录票据…");
                const PandaScanResult scanResult = PandaScanQRCode(scanUrl, ticket, gameType);
                if (!scanResult.ok())
                {
                    // 按错误码分流：终局错误判死换票，网络错误退避重试。
                    // 以前两种情况都显示同一句「换票失败」，用户既看不出原因，
                    // 也分不清是「码废了」还是「网卡了」。
                    if (scanResult.terminal())
                    {
                        markTicketDead(ticket);
                        APPLOG_WARN("QRStream: ticket terminal, app_id=" + std::to_string(static_cast<int>(gameType)) +
                                    " retcode=" + std::to_string(scanResult.retcode) +
                                    " msg=" + scanResult.message);
                        Q_EMIT statusText(scanResult.retcode == -107
                            ? QString::fromUtf8("该二维码已被使用，等主播刷新新的码（自动跳过此码）")
                            : QString::fromUtf8("该二维码已过期，等主播刷新新的码（自动跳过此码）"));
                    }
                    else
                    {
                        const int backoff = noteTransientFailure();
                        APPLOG_WARN("QRStream: ticket transient failure, retcode=" +
                                    std::to_string(scanResult.retcode) + " backoffMs=" + std::to_string(backoff));
                        Q_EMIT statusText(QString::fromUtf8("换票失败（网络/服务异常），%1ms 后重试…").arg(backoff));
                    }
                    endInflight();
                    return;
                }
                clearFailState();
                setLastTicket(ticket, scanResult.passportQrUrl);
                if (m_firstFrameAt.time_since_epoch().count() != 0)
                {
                    APPLOG_INFO("QRStream: qr detected  sinceFirstFrameMs=" +
                        std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - m_firstFrameAt).count()));
                }
                bool autoLogin = false;
                {
                    nlohmann::json config = nlohmann::json::parse(m_config->getConfig(), nullptr, false);
                    if (!config.is_discarded() && config.is_object())
                        autoLogin = config.value("auto_login", false);
                    else
                        APPLOG_ERROR("QRStream: config parse failed (official)");
                }
                if (autoLogin)
                {
                    Q_EMIT statusText("二维码已识别，自动登录中…");
                    try { continueLastLogin(); }
                    catch (const std::exception& e) { APPLOG_ERROR(std::string("QRStream continueLastLogin: ") + e.what()); }
                    catch (...) { APPLOG_ERROR("QRStream continueLastLogin unknown exception"); }
                    // 自动登录是同步完成的，没有等待期，不设闸门。
                    Q_EMIT statusText(QString::fromUtf8("自动登录成功，继续监视直播间（不停流）"));
                }
                else
                {
                    // 先立闸门再发确认信号：UI 收到 loginConfirm 后立刻就可能
                    // 触发 continueLastLogin()，闸门晚一步立就等于没立。
                    m_waitingSinceMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
                    m_waitingConfirm.store(true);
                    Q_EMIT statusText("二维码已识别，等待确认登录…");
                    Q_EMIT loginConfirm(gameType, false);
                }
                // 不再 stop()：扫中之后继续监视，否则主播换第二张码就再也抓不到。
                // 同一张码不会重复换票，由 isSameLastTicket() 哨兵 + 确认闸门 +
                // 判死记忆（isDeadTicket）三重保证。
                endInflight();
            });
        }
        av_frame_unref(pAVFrame);
        av_packet_unref(pAVPacket);
    }
}

void QRCodeForStream::LoginBH3BiliBili()
{
    // 同 LoginOfficial()：识别器槽位表在本轮开始时取一次，按值捕获进每个任务。
    const auto scannerSlotList = scannerSlots();
    while (m_stop.load() && !isInterruptionRequested())
    {
        if (av_read_frame(pAVFormatContext, pAVPacket) < 0)
        {
            ret = ScanRet::LIVESTOP;
            break;
        }
        if (pAVPacket->stream_index != videoStreamIndex)
        {
            continue;
        }
        avcodec_send_packet(pAVCodecContext, pAVPacket);
        if (pAVFrame == nullptr)
        {
            std::cerr << "Error allocating frame" << std::endl;
            ret = ScanRet::LIVESTOP;
            break;
        }

        while (avcodec_receive_frame(pAVCodecContext, pAVFrame) == 0)
        {
            const bool needDecodeThisFrame = (frameCount++ % frameStep) == 0;
            if (!m_firstFrameLogged)
            {
                m_firstFrameLogged = true;
                m_firstFrameAt = std::chrono::steady_clock::now();
                APPLOG_INFO("QRStream: first decoded frame arrived");
                Q_EMIT statusText("已连上直播流，开始识别二维码…");
            }
            if (!needDecodeThisFrame)
            {
                av_frame_unref(pAVFrame);
                continue;
            }
            cv::Mat img(videoStreamHeight, videoStreamWidth, CV_8UC3);
            uint8_t* dstData[1] = { img.data };
            const int dstLinesize[1] = { static_cast<int>(img.step) };
            sws_scale(pSwsContext, pAVFrame->data, pAVFrame->linesize, 0, pAVFrame->height,
                      dstData, dstLinesize);
#ifndef SHOW
            cv::imshow("Video_Stream", img);
            cv::waitKey(1);
#endif
            threadPool.tryStart([this, img = std::move(img), scannerSlotList]() {
                // 同 LoginOfficial()：把 [&] 与 thread_local 一起去掉，理由见那处注释。
                std::string str = decodeWithSharedScanner(scannerSlotList, img);
                std::string ticket;
                if (!parseOfficialQRCode(str, ticket) || gameType != GameType::Honkai3)
                {
                    return;
                }
                // 已经处理过一轮的票不再重复触发，理由同官方分支。
                if (isRejectedTicket(ticket))
                {
                    return;
                }
                // 等待确认期间不处理新票据：既不换票也不覆盖 lastQrCode。
                // 超时自动放开，理由见 clearWaitingConfirm 的注释。
                if (m_waitingConfirm.load() && !expireWaitingConfirmIfStale())
                {
                    return;
                }
                if (isSameLastTicket(ticket))
                {
                    return;
                }
                // 判死的票不再重投，理由同官方分支。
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
                    // BH3 分支没有 passportQrUrl，用单参重载只更新票据，
                    // 保留官方分支留下的 lastQrCode 原值。
                    setLastTicket(ticket);
                    bool autoLogin = false;
                    {
                        nlohmann::json config = nlohmann::json::parse(m_config->getConfig(), nullptr, false);
                        if (!config.is_discarded() && config.is_object())
                            autoLogin = config.value("auto_login", false);
                        else
                            APPLOG_ERROR("QRStream: config parse failed (bh3)");
                    }
                    if (autoLogin)
                    {
                        try { continueLastLogin(); }
                        catch (const std::exception& e) { APPLOG_ERROR(std::string("QRStream continueLastLogin: ") + e.what()); }
                        catch (...) { APPLOG_ERROR("QRStream continueLastLogin unknown exception"); }
                        // 自动登录是同步完成的，没有等待期，不设闸门。
                        Q_EMIT statusText(QString::fromUtf8("自动登录成功，继续监视直播间（不停流）"));
                    }
                    else
                    {
                        // 先立闸门再发确认信号，理由同官方分支。
                        m_waitingSinceMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count());
                        m_waitingConfirm.store(true);
                        Q_EMIT statusText(QString::fromUtf8("二维码已识别，等待确认登录…"));
                        Q_EMIT loginConfirm(GameType::Honkai3_BiliBili, false);
                    }
                }
                else
                {
                    // scanCheck 的失败语义分不清「码废了」和「网卡了」，
                    // 一律按可重试处理并退避，避免同一张票被逐帧重投。
                    const int backoff = noteTransientFailure();
                    APPLOG_WARN("QRStream(bh3): scan failed, backoffMs=" + std::to_string(backoff));
                    Q_EMIT statusText(QString::fromUtf8("换票失败，%1ms 后重试…").arg(backoff));
                }
                // 不再 stop()：扫中之后继续监视，理由见官方分支同处注释。
                endInflight();
            });
        }
        av_frame_unref(pAVFrame);
        av_packet_unref(pAVPacket);
    }
}

void QRCodeForStream::setStreamHW()
{
    if (pAVCodecContext->width < pAVCodecContext->height ||
        pAVCodecContext->height == 480 ||
        pAVCodecContext->height == 720)
    {
        videoStreamWidth = pAVCodecContext->width;
        videoStreamHeight = pAVCodecContext->height;
    }
    else
    {
        videoStreamWidth = pAVCodecContext->width / 1.5;
        videoStreamHeight = pAVCodecContext->height / 1.5;
    }
}

// —— lastTicket / lastQrCode 的加锁访问器 ——
// 这两个字段继承自 ScannerBase（裸 std::string）：写入在识别线程（线程池 lambda），
// 读取与清除在 UI 线程，无锁并发是 UB。全部收束到下面这组访问器里。

void QRCodeForStream::setLastTicket(const std::string& ticket, const std::string& qrCode)
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    // 两行必须在同一把锁内写完：UI 侧拿票时是一次性拷走两者，
    // 中间不能出现只写了一半的窗口（lastTicket 已更新、lastQrCode 还是旧的）。
    lastTicket = ticket;
    lastQrCode = qrCode;
}

void QRCodeForStream::setLastTicket(const std::string& ticket)
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    // BH3 分支没有 passportQrUrl，只更新票据，保留 lastQrCode 原值。
    lastTicket = ticket;
}

bool QRCodeForStream::isSameLastTicket(const std::string& ticket) const
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    return lastTicket == ticket;
}

bool QRCodeForStream::isRejectedTicket(const std::string& ticket) const
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    return !m_rejectedTicket.empty() && m_rejectedTicket == ticket;
}

void QRCodeForStream::clearRejectedTicket()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    m_rejectedTicket.clear();
}

std::string QRCodeForStream::lastTicketSnapshot() const
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    return lastTicket;
}

std::string QRCodeForStream::lastQrCodeSnapshot() const
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    return lastQrCode;
}

void QRCodeForStream::clearLastTicket()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    lastTicket.clear();
    lastQrCode.clear();
}

// —— 换票失败记忆 / 在飞占位 ——

bool QRCodeForStream::isDeadTicket(const std::string& ticket) const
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

void QRCodeForStream::markTicketDead(const std::string& ticket)
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    m_deadTicket = ticket;
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    // 判死的票压 8 秒再放行：主播原地刷新二维码时票号会变（新票照常处理），
    // 只有「同一张码还挂在画面上」这种情况会被挡住，而这正是要挡的。
    m_deadUntilMs = now + kDeadTicketTtlMs;
}

int QRCodeForStream::noteTransientFailure()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    // 不用 std::min：<windows.h> 把 min 定义成宏，(std::min)(...) 才不会被打断，
    // 这里直接手写更省事。
    m_failStreak = (m_failStreak < 6) ? (m_failStreak + 1) : 6;
    const int backoff = 150 * (1 << (m_failStreak - 1));
    return (backoff < kMaxBackoffMs) ? backoff : kMaxBackoffMs;
}

void QRCodeForStream::clearFailState()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    m_failStreak = 0;
    m_deadTicket.clear();
    m_deadUntilMs = 0;
}

void QRCodeForStream::clearDeadTicket()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    m_deadTicket.clear();
    m_deadUntilMs = 0;
    m_failStreak = 0;
    m_inflightTicket.clear();
}

bool QRCodeForStream::tryBeginInflight(const std::string& ticket)
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    if (!m_inflightTicket.empty())
    {
        // 已经有一张票在飞。只有「同一张票」会被挡；不同票也挡，
        // 因为换票结果要写进 lastTicket/lastQrCode 这一对，两个并发会串台。
        return false;
    }
    m_inflightTicket = ticket;
    return true;
}

void QRCodeForStream::endInflight()
{
    std::lock_guard<std::mutex> lk(m_ticketMtx);
    m_inflightTicket.clear();
}

// —— 等待确认闸门 ——

void QRCodeForStream::clearWaitingConfirm()
{
    m_waitingConfirm.store(false);
    m_waitingSinceMs.store(0);
    // 这张票已经走过一轮确认流程（取消 / 超时 / 已提交登录）：
    // 记进 m_rejectedTicket 让它不再重复触发，同时清掉 lastTicket。
    //
    // 不能只是 clearLastTicket()：那样同一帧里还挂在画面上的二维码会
    // 立刻重新换票并再弹一次确认框（实测约 1 次/秒），用户关不掉。
    // 也不能只保留 lastTicket：那这张码就再也不能重试了。
    {
        std::lock_guard<std::mutex> lk(m_ticketMtx);
        if (!lastTicket.empty())
        {
            m_rejectedTicket = lastTicket;
        }
        lastTicket.clear();
        lastQrCode.clear();
    }
}

bool QRCodeForStream::expireWaitingConfirmIfStale()
{
    if (!m_waitingConfirm.load()) return false;
    const long long since = m_waitingSinceMs.load();
    if (since == 0) return false;
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch()).count();
    if (now - since < kWaitingConfirmTimeoutMs) return false;
    // 看门狗兜底：闸门是粘的，UI 侧漏调 clearWaitingConfirm() 时
    // 整轮会一直静默，这里超时后强行放开。
    clearWaitingConfirm();
    APPLOG_INFO("QRStream: 等待确认超时 " + std::to_string(kWaitingConfirmTimeoutMs / 1000) +
                "s，放开闸门继续识别");
    Q_EMIT statusText(QString::fromUtf8("确认超时，已继续监视直播间…"));
    return true;
}

void QRCodeForStream::stop()
{
    m_stop.store(false);
    // 同步打断可能正卡在 av_read_frame 里的解码线程。
    // 只置 m_stop 的话，ffmpeg 在断流 / CDN 无响应时能阻塞十几秒，
    // 这期间线程一直「在运行」，下一次 start() 会被 Qt 静默忽略 ——
    // 这正是「监视完一个直播间，再监视第二个没反应」的根因。
    m_abort.store(true);
}

int QRCodeForStream::InterruptCb(void* opaque)
{
    const auto* self = static_cast<QRCodeForStream*>(opaque);
    if (self == nullptr) return 0;
    // 返回非 0 = 立刻中止当前阻塞的 IO 操作
    return (self->m_abort.load() || self->isInterruptionRequested()) ? 1 : 0;
}

bool QRCodeForStream::startScan()
{
    // QThread::start() 对「已在运行」的线程是空操作：不报错、不重启。
    // 上一轮扫码结束后解码线程可能还卡在 av_read_frame（B 站断流最长十几秒）
    // 或 waitForDone(kPoolDrainMs)，此时再 start() 什么都不会发生 ——
    // 日志里能看到 GetStreamLink 成功、却没有 QRStream init，正是这个症状。
    if (isRunning())
    {
        APPLOG_WARN("QRStream: still running from previous round, forcing restart");
        m_stop.store(false);
        m_abort.store(true);
        requestInterruption();
        if (!wait(kRestartJoinMs))
        {
            // 同上：这里原来 QThread::terminate 再 wait(1500)，等于用 TerminateThread
            // 在任意指令边界杀线程 —— 栈上的 QThreadPool / mutex 永不析构，
            // worker 与其 thread_local QRScanner 就地泄漏并原地反复叠加，
            // 正是 minidump 里 WeChatQRCode 析构链那条崩溃路径的起点。
            // 改成只报告，交给 UI 提示「请稍候」，下一次点击再试。
            APPLOG_ERROR("QRStream: previous decode thread still running; refuse to restart");
            return false;
        }
    }
    // 复位状态，让新一轮从干净起点开始
    m_abort.store(false);
    m_stop.store(true);
    ret = ScanRet::UNKNOW;
    // 闸门是粘的：上一轮留下的 true 会让整轮静默（安卓端踩过同构缺陷），
    // 必须在这里复位。clearWaitingConfirm() 内部会一并清空 lastTicket/lastQrCode。
    clearWaitingConfirm();
    // 新一轮换房间 / 重新开始监视：上一轮拒掉的票号不该带到这一轮。
    clearRejectedTicket();
    // 同上：判死的票、退避计数、在飞占位都清掉，让新一轮从干净起点开始。
    // 用户点「重新开始」的语义就是「再试一次」，上一轮的 -107 不该继续压着。
    clearDeadTicket();
    m_firstFrameLogged = false;
    m_firstFrameAt = std::chrono::steady_clock::time_point{};
    frameCount = 0;
    start();
    return isRunning();
}

void QRCodeForStream::setUrl(const std::string& url, const std::map<std::string, std::string> heard)
{
    // 加锁赋值：这是个会被 UI 线程写、解码线程读的字段。
    // init() 那边读的是加锁拷出来的副本，两边不再共享缓冲区。
    {
        std::lock_guard<std::mutex> lk(m_urlMtx);
        streamUrl = url;
    }
    // 全部存成纯数据。原来这里直接往成员 pAvdictionary 里塞，而 init() 第一件事
    // 就是 ReleaseAvResources() 把它释放掉 —— B 站必须的 Referer 就这样被丢了，
    // 表现为「直播流初始化失败(403)」。改成每次 open 现造字典。
    m_urlOptions.clear();
    for (const auto& it : heard)
    {
        m_urlOptions[it.first] = it.second;
    }
    m_urlOptions["max_delay"] = "0";
    // —— 低延迟三件套 ——
    // fflags=nobuffer：输入包不进缓冲队列，来一包解一包。
    //   默认会先攒一批再交出去，画面比真实直播慢 1~3 秒；抢码等于白送对手几秒。
    m_urlOptions["fflags"] = "nobuffer";
    m_urlOptions["flags"] = "low_delay";
    // probesize/analyzeduration：早先 1024 探测不到流信息（偶发初始化失败），
    // 后来放宽到 1MB/2s 又让 find_stream_info 必须攒够数据才返回，直接推迟首帧。
    // FLV 直播流的头 + 首个 video tag 在几十 KB 内就齐了，128K/0.5s 足够。
    m_urlOptions["probesize"] = "131072";
    m_urlOptions["analyzeduration"] = "500000";
    m_urlOptions["packetsize"] = "128";
    m_urlOptions["rtbufsize"] = "0";
    m_urlOptions["delay"] = "0";
    m_urlOptions["buffer_size"] = "65536";
    // 建立连接的超时：5s 跨网偏紧，15s 又让卡死的连接拖太久，6s 折中
    m_urlOptions["rw_timeout"] = "6000000";
    m_urlOptions["reconnect"] = "1";
    m_urlOptions["reconnect_streamed"] = "1";
    m_urlOptions["reconnect_delay_max"] = "1";
    // B 站 CDN 会校验 Referer：调用方没给就补一个默认值，否则必然 403。
    if (m_urlOptions.find("headers") == m_urlOptions.end() &&
        m_urlOptions.find("referer") == m_urlOptions.end())
    {
        m_urlOptions["headers"] =
            "Referer: https://live.bilibili.com/\r\nOrigin: https://live.bilibili.com\r\n";
    }
    if (m_urlOptions.find("user_agent") == m_urlOptions.end())
    {
        m_urlOptions["user_agent"] =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
            "(KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36";
    }
}

AVDictionary* QRCodeForStream::buildInputOptions() const
{
    AVDictionary* dict = nullptr;
    for (const auto& [k, v] : m_urlOptions)
    {
        av_dict_set(&dict, k.c_str(), v.c_str(), 0);
    }
    return dict;
}


// ---------------------------------------------------------------------------
// 幂等释放 av 资源
//
// 关键点：所有 ffmpeg 的 free/close 都是"传地址"，成功后会把指针置 nullptr，
// 但 sws_freeContext 是"传值"，不会置空 —— 必须手动置。
// 这个函数可以被 init() 和 run() 反复调用，保证不会重复释放。
// ---------------------------------------------------------------------------
void QRCodeForStream::ReleaseAvResources()
{
    // 先关解码器上下文（它引用了 format 内部的 codecpar）
    if (pAVCodecContext)
    {
        avcodec_free_context(&pAVCodecContext);
        pAVCodecContext = nullptr;
    }
    if (pSwsContext)
    {
        sws_freeContext(pSwsContext);
        pSwsContext = nullptr;   // ← sws_freeContext 自己不会置空
    }
    if (pAVFrame)
    {
        av_frame_free(&pAVFrame);
        pAVFrame = nullptr;
    }
    if (pAVPacket)
    {
        av_packet_free(&pAVPacket);
        pAVPacket = nullptr;
    }
    if (pAVFormatContext)
    {
        avformat_close_input(&pAVFormatContext);
        pAVFormatContext = nullptr;
    }
    if (pAvdictionary)
    {
        av_dict_free(&pAvdictionary);
        pAvdictionary = nullptr;
    }
    videoStreamIndex = 0;
    videoStreamWidth = 0;
    videoStreamHeight = 0;
    videoStreamFps = 60;
}

auto QRCodeForStream::init() -> bool
{
    // 上一轮 run() 末尾线程池没按时排空，AV 资源被推迟到这里释放。
    // 必须排在最前面：此刻新一轮还没造任何资源，旧线程也已停，
    // 迟到的 lambda 也早就跑完了 —— 这是唯一安全的释放时机。
    if (m_pendingAvRelease.exchange(false))
    {
        APPLOG_WARN("QRStream: releasing AV resources deferred from previous round");
        ReleaseAvResources();
    }
    // 每次 init 都从干净状态开始。之前漏了这步，第二次监视会复用
    // 上一轮已释放的 codec/sws 指针，直接 use-after-free 崩溃。
    ReleaseAvResources();
    m_initError.clear();
    const auto initStart = std::chrono::steady_clock::now();

    // 全程用本地副本，不再读成员 streamUrl。
    //
    // WindowMain::onStartStream 里 setUrl() / setServerType() / setLoginInfo1()
    // 都发生在 startScan() 之前，而上一轮的解码线程可能还没退干净 —— 那时
    // setUrl 对 streamUrl 的赋值会重新分配缓冲区，正在 avformat_open_input
    // 里用着的 streamUrl.c_str() 指针当场悬垂（这就是崩溃报告里的缺陷 B）。
    // 拷一份出来，后续只用副本，赋值与读取之间就没有共享内存了。
    const std::string urlCopy = [&] {
        std::lock_guard<std::mutex> lk(m_urlMtx);
        return streamUrl;
    }();

    // 打开输入流：失败时重建字典重试一次。
    // B 站/抖音的 CDN 边缘节点存在偶发握手失败，重试能覆盖掉大部分抖动。
    bool opened = false;
    for (int attempt = 0; attempt < 2 && !opened; ++attempt)
    {
        if (pAVFormatContext != nullptr)
        {
            avformat_close_input(&pAVFormatContext);
        }
        pAVFormatContext = avformat_alloc_context();
        if (pAVFormatContext == nullptr)
        {
            continue;
        }

        // 用现造的选项字典：pAvdictionary 已被 ReleaseAvResources() 释放，
        // 里面不可能还有 Referer。
        AVDictionary* opts = buildInputOptions();

        // —— 中断回调 ——
        // 必须在 open 之前挂上，ffmpeg 才会在 connect / read 的每一轮循环里问一次。
        // 没有它，stop() 置了标志也得等 av_read_frame 自己超时（B 站断流可达十几秒），
        // 而这段时间线程仍算 running，下一轮 start() 就被 Qt 丢掉。
        pAVFormatContext->interrupt_callback.callback = &QRCodeForStream::InterruptCb;
        pAVFormatContext->interrupt_callback.opaque = this;

        const int rc = avformat_open_input(&pAVFormatContext, urlCopy.c_str(), nullptr, &opts);
        av_dict_free(&opts);

        if (rc == 0)
        {
            opened = true;
            break;
        }
        std::cerr << "avformat_open_input failed rc=" << rc
                  << " attempt=" << attempt << std::endl;
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
    }
    if (!opened)
    {
        ReleaseAvResources();
        return false;
    }
    if (avformat_find_stream_info(pAVFormatContext, NULL) < 0)
    {
        std::cerr << "Error finding stream information" << std::endl;
        ReleaseAvResources();
        return false;
    }
    AVStream* videoStream = nullptr;
    for (int i = 0; i < pAVFormatContext->nb_streams; i++)
    {
        if (pAVFormatContext->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
        {
            videoStream = pAVFormatContext->streams[i];
            break;
        }
    }
    if (videoStream == nullptr)
    {
        m_initError = "流里没有视频轨道";
        APPLOG_ERROR("QRStream init: no video stream found (nb_streams=" +
                     std::to_string(pAVFormatContext->nb_streams) + ")");
        ReleaseAvResources();
        return false;
    }
    videoStreamIndex = videoStream->index;
    const AVCodec* decoder{ avcodec_find_decoder(videoStream->codecpar->codec_id) };
    if (decoder == nullptr)
    {
        m_initError = "找不到对应的解码器";
        APPLOG_ERROR("QRStream init: decoder not found for codec_id=" +
                     std::to_string(videoStream->codecpar->codec_id));
        ReleaseAvResources();
        return false;
    }
    pAVCodecContext = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(pAVCodecContext, videoStream->codecpar);
    if (avcodec_open2(pAVCodecContext, decoder, NULL) < 0)
    {
        m_initError = "解码器初始化失败";
        APPLOG_ERROR("QRStream init: avcodec_open2 failed, decoder=" +
                     std::string(decoder->name ? decoder->name : "?"));
        ReleaseAvResources();
        return false;
    }
    setStreamHW();

    // 读流帧率用于自适应节流。avg_frame_rate 对直播流有时是 0/0，
    // 此时退回 r_frame_rate，再不行按 60 保守估计。
    {
        AVStream* vstream = pAVFormatContext->streams[videoStreamIndex];
        AVRational fr = vstream->avg_frame_rate;
        if (fr.num <= 0 || fr.den <= 0)
        {
            fr = vstream->r_frame_rate;
        }
        const double fps = (fr.num > 0 && fr.den > 0) ? av_q2d(fr) : 0.0;
        videoStreamFps = (fps > 1.0 && fps < 240.0) ? static_cast<int>(fps + 0.5) : 60;
        // 逐帧送检（frameStep 恒为 1）。
        // 曾经按帧率抽帧到 20fps，理由是「池子扛不住、丢了反而更慢」，但代价
        // 被低估了：主播刷新二维码时新码往往只停留一两百毫秒，60fps 下就是
        // 6~12 帧，抽掉 2/3 后只剩 2~4 次机会；而 WeChatQRCode 单帧只要几毫秒，
        // 3 线程池完全吃得下。参考工程 MHY_Scanner2-main 就是逐帧全送。
        frameStep = 1;
        frameCount = 0;
        APPLOG_INFO("QRStream: stream " + std::to_string(pAVCodecContext->width) + "x" +
                    std::to_string(pAVCodecContext->height) + " @" + std::to_string(videoStreamFps) +
                    "fps -> target " + std::to_string(videoStreamWidth) + "x" +
                    std::to_string(videoStreamHeight) +
                    " frameStep=" + std::to_string(frameStep));
    }

    pSwsContext = sws_getContext(
        pAVCodecContext->width, pAVCodecContext->height, pAVCodecContext->pix_fmt,
        videoStreamWidth, videoStreamHeight, AV_PIX_FMT_BGR24, SWS_BILINEAR, NULL, NULL, NULL);
    if (pSwsContext == nullptr)
    {
        APPLOG_ERROR("QRStream init: sws_getContext failed");
        m_initError = "像素格式转换初始化失败";
        ReleaseAvResources();
        return false;
    }
    pAVPacket = av_packet_alloc();
    pAVFrame = av_frame_alloc();
    if (pAVPacket == nullptr || pAVFrame == nullptr)
    {
        APPLOG_ERROR("QRStream init: packet/frame alloc failed");
        m_initError = "内存分配失败";
        ReleaseAvResources();
        return false;
    }
    APPLOG_INFO("QRStream init: ready  codec=" +
                std::string(decoder->name ? decoder->name : "?") + "  src=" +
                std::to_string(pAVCodecContext->width) + "x" +
                std::to_string(pAVCodecContext->height) + "  dst=" +
                std::to_string(videoStreamWidth) + "x" + std::to_string(videoStreamHeight) +
                "  initMs=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - initStart).count()));
    return true;
}

void QRCodeForStream::continueLastLogin()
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

void QRCodeForStream::run()
{
    threadPool.setMaxThreadCount(threadNumber);
    m_stop.store(true);
    ret = ScanRet::UNKNOW;
    // 新一轮开始必须复位闸门：上一轮留下的 true 会让整轮静默，
    // 直到 25 秒看门狗才发现（安卓端真实踩过的同构缺陷）。
    clearWaitingConfirm();
    clearRejectedTicket();
    clearDeadTicket();
    //TODO 获取直播流地址放在这里
    if (init())
    {
#ifndef SHOW
        cv::namedWindow("Video_Stream", cv::WINDOW_AUTOSIZE);
        cv::resizeWindow("Video_Stream", videoStreamWidth / 2, videoStreamHeight / 2);
#endif
        switch (servertype)
        {
            using enum ServerType;
        case Official:
            LoginOfficial();
            break;
        case BH3_BiliBili:
            LoginBH3BiliBili();
            break;
        default:
            break;
        }
    }
    else
    {
        ret = ScanRet::STREAMERROR;
    }
    if (ret == ScanRet::LIVESTOP || ret == ScanRet::STREAMERROR)
    {
        emit loginResults(ret);
    }

    // 顺序很关键：先让线程池里排队/运行中的识别任务结束，
    // 再释放 av 资源。反过来的话，那些 lambda 会访问已释放的
    // pAVFormatContext / pAVFrame，表现为随机闪退。
    // 用 tryTakeForAll + 超时，避免断流时无限等。
    if (!threadPool.waitForDone(kPoolDrainMs))
    {
        // 超时说明还有 lambda 在跑；这时 ReleaseAvResources() 会把它们脚下的
        // pAVFormatContext / pAVFrame 抽走 → 随机闪退。推迟到下一轮 init() 开头。
        APPLOG_ERROR("QRStream: decode pool not drained in time; defer AV release");
        m_pendingAvRelease.store(true);
    }
    else
    {
#ifndef SHOW
        cv::destroyWindow("Video_Stream");
#endif
        ReleaseAvResources();
    }
}
