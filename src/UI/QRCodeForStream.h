#pragma once

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>
};

#include <QThread>
#include <QMutex>
#include <QString>
#include <QtConcurrent/QtConcurrent>
#include <QFuture>
#include <QThreadPool>

#include "ApiDefs.hpp"
#include "ConfigDate.h"
#include "ScannerBase.hpp"

class QRCodeForStream final :
    public QThread,
    public ScannerBase
{
    Q_OBJECT
public:
    QRCodeForStream(QObject* parent = nullptr);
    ~QRCodeForStream();
    Q_DISABLE_COPY_MOVE(QRCodeForStream)

    void setLoginInfo(const std::string_view uid, const std::string_view gameToken);
    void setLoginInfo(const std::string_view uid, const std::string_view gameToken, const std::string& name);
    void setLoginInfo1(const std::string_view uid, const std::string_view stoken, const std::string_view mid);
    void setServerType(const ServerType servertype);
    void setUrl(const std::string& url, const std::map<std::string, std::string> heard = {});
    auto init() -> bool;
    void run();
    void stop();
    /// 停掉上一轮（若有）再启动新一轮。
    /// QThread::start() 对仍在运行的线程是空操作——上一轮还卡在
    /// av_read_frame / waitForDone 里时，直接 start() 会被 Qt 静默丢弃，
    /// 表现为「监视完一个直播间后，监视第二个就没反应」。
    /// 这里先请求中断 + 限时等待；超时不再 terminate（那是撕裂线程，
    /// 见 .cpp 里析构函数的注释），直接返回 false 让 UI 提示稍候。
    /// 返回 false 表示旧线程无法回收（此时不应继续 setLoginInfo/setUrl）。
    bool startScan();
    void continueLastLogin();

    /// 放开「等待确认」闸门：清掉待确认票据并允许处理下一张码。
    /// UI 在「用户点取消 / 确认框超时 / 登录已提交」三条路上都必须调用，
    /// 否则解码线程会一直卡在闸门处（这个 bug 安卓端踩过：闸门是粘的，
    /// 一旦为 true 整轮静默，直到 25 秒看门狗）。
    /// 调用线程不限：本方法只做两个原子写 + 一次加锁清空，可被 UI 线程
    /// 与解码线程并发调用。
    void clearWaitingConfirm();

    /// 加锁清空 lastTicket / lastQrCode（两者一起清）。
    /// 公开出去是为了让 UI 在「确认已提交」后主动作废这张票，
    /// 使同一张码可以再次触发一轮换票。
    void clearLastTicket();

    /// 清掉「已被拒」的那张票，允许它再次触发确认流程。
    /// 只在新一轮开始时调用（换房间 / 重新开始监视）。
    void clearRejectedTicket();

    /// 上一次 init 失败的具体原因（空 = 没失败）。
    /// 供 UI 在弹「直播流初始化失败」时带上可诊断的细节。
    const std::string& initError() const { return m_initError; }

Q_SIGNALS:
    void loginResults(const ScanRet ret);
    void loginConfirm(const GameType gameType, bool b);
    /// 运行状态文本（「监视 xxx 直播间中」「识别二维码中」「扫码失败，继续识别」…）。
    /// 主页状态框直接显示这些行，替代频繁弹窗。
    void statusText(const QString& text);

private:
    // 这里原来有一把 std::mutex mtx，用来保证「同一时刻只有一张票在换」。
    // 它已经从成员里删掉：那把锁被持有到换票 + 确认 + 发信号全部结束，
    // 把网络 IO 圈在锁内（单次 6s，auto_login=1 时 18s），期间其它 worker
    // 的 try_lock 必然失败 → 整帧丢弃。现在改用 m_inflightTicket 占位，
    // 锁内只做微秒级判断，网络请求全部在锁外。
    void LoginOfficial();
    void LoginBH3BiliBili();
    void setStreamHW();
    /// 喂给 ffmpeg 的中断回调：m_abort 置位时立刻打断阻塞中的 IO。
    static int InterruptCb(void* opaque);

    /// 幂等释放 ffmpeg 资源：可重复调用，全部指针释放后置 nullptr。
    /// 之前 init()/run() 各自零散释放，漏置空导致重连时 use-after-free。
    void ReleaseAvResources();
    /// 按 m_urlOptions 现造一份输入选项字典（调用方负责 av_dict_free）。
    /// 不能直接用成员 pAvdictionary：init() 第一步就 ReleaseAvResources()，
    /// 会把 setUrl() 刚塞进去的 Referer 一并释放掉 —— B 站 CDN 校验 Referer，
    /// 丢了就 403，表现为「直播流初始化失败」。
    AVDictionary* buildInputOptions() const;

    // 必须是第一个声明的数据成员 —— 析构顺序的决定项。
    //
    // C++ 的成员按声明逆序析构，而 QThreadPool 的析构会等所有任务结束。
    // 原来 threadPool 声明在 m_stop / m_ticketMtx 之前，于是那两个先被销毁，
    // 池里还在跑的 worker 去读它们时读到的就是已释放内存 ——
    // 0xC0000005 (READ at 0x48) 的两次崩溃正是这个形状。
    // 把它挪到最前面，析构顺序就变成「最后销毁 threadPool」＝
    // 「先等所有 worker 退出，再销毁它们脚下的成员」。
    QThreadPool threadPool;

    std::string streamUrl{};
    /// 保护 streamUrl：UI 线程在 setUrl() 里写，解码线程在 init() 里读。
    /// 不加锁时，setUrl 的重新分配会让正在 avformat_open_input 里用着的
    /// c_str() 指针当场悬垂 —— 崩溃报告里的缺陷 B。
    std::mutex m_urlMtx;
    /// setUrl() 传进来的全部选项（纯数据，不随 av 资源释放）
    std::map<std::string, std::string> m_urlOptions;
    std::string m_name;
    ConfigDate* m_config;
    ServerType servertype;
    ScanRet ret = ScanRet::UNKNOW;
    AVDictionary* pAvdictionary;
    AVFormatContext* pAVFormatContext;
    AVCodecContext* pAVCodecContext;
    SwsContext* pSwsContext;
    AVFrame* pAVFrame;
    AVPacket* pAVPacket;
    int videoStreamIndex{ 0 };
    int videoStreamWidth{};
    int videoStreamHeight{};
    /// 流帧率（仅用于日志，便于排查积压）
    int videoStreamFps{ 60 };
    /// 抽帧步长：每 N 帧才送一张进识别。60fps 下 3 帧≈50ms 一张，
    /// 二维码至少停留几百毫秒，识别密度远够；省下的算力用来降低单帧延迟。
    int frameStep{ 1 };
    /// 已读到的视频帧计数（decode 线程独占，无需原子）
    int frameCount{ 0 };
    /// 首帧到达时刻，用于统计「点击→出画面」的真实延迟
    std::chrono::steady_clock::time_point m_firstFrameAt{};
    bool m_firstFrameLogged{ false };
    /// init() 失败的具体原因，供 UI 提示
    std::string m_initError;
    /// 解码线程数。逐帧送检（frameStep=1）时 60fps 流每秒 60 张，
    /// 2 个线程会长期排队、tryStart 满则丢帧；3 个刚好接住。
    const int threadNumber{ 3 };
    /// 线程池收尾等待上限（毫秒）。断流时不能无限等，否则 UI 卡死。
    static constexpr int kPoolDrainMs{ 3000 };
    /// 析构时等待解码线程退出的上限（毫秒）
    static constexpr int kThreadJoinMs{ 5000 };
    std::atomic<bool> m_stop;
    /// 上一轮 run() 的线程池没能按时排空时置位：说明池里还有 lambda 在跑，
    /// 它们脚下就是 pAVFormatContext / pAVFrame。此时直接 ReleaseAvResources()
    /// 等于把资源从正在运行的识别任务手里抽走 → 随机闪退。
    /// 置位后推迟到下一轮 init() 的最开头（还没造新资源、旧线程已停）再释放。
    std::atomic<bool> m_pendingAvRelease{ false };
    /// 中断标志：喂给 ffmpeg 的 interrupt_callback。
    /// av_read_frame 在断流/卡流时能阻塞十几秒，光靠 m_stop 无法及时唤醒；
    /// 有了它 interrupt_callback 可以立刻把阻塞的 IO 打断，线程才能按时退出。
    std::atomic<bool> m_abort{ false };
    /// 等待用户确认登录的闸门。为 true 期间 decode 线程不再处理新票据
    /// （不是停流，是暂停换票）：否则 lastQrCode 会被下一张码覆盖，
    /// 用户点「登录」时提交的是新码，属于错票。
    std::atomic<bool> m_waitingConfirm{ false };
    /// 进入等待确认的时刻（steady_clock 毫秒），用于超时放开。
    std::atomic<long long> m_waitingSinceMs{ 0 };
    /// 等待确认的时长上限，对齐安卓端。
    static constexpr int kWaitingConfirmTimeoutMs{ 25000 };
    /// 检查闸门是否已超时；超时则放开闸门并回报状态文本。
    /// 返回 true 表示闸门已放开（调用方可以继续处理这张码），
    /// false 表示仍在等待确认窗口内（调用方应直接返回）。
    bool expireWaitingConfirmIfStale();

    /// 保护 lastTicket / lastQrCode。这两个字段继承自 ScannerBase（裸 std::string），
    /// 写入发生在识别线程（线程池里的 lambda），读取与清除发生在 UI 线程
    /// （continueLastLogin / clearWaitingConfirm / startScan），
    /// 无锁并发在标准上是 UB，真机上表现为偶发崩溃或把已释放的缓冲区当票据发出去。
    /// 用一把专用小锁而不是复用 mtx：mtx 保护的是「解码线程与 UI 的生命周期」，
    /// 而这里只保护两个字符串；且 continueLastLogin 要持票做网络请求，
    /// 不能把整个确认闸门一起挡住。
    mutable std::mutex m_ticketMtx;

    /// 已经走过一轮确认流程的票号（用户取消 / 超时 / 已提交登录）。
    ///
    /// 没有它的话：取消之后 lastTicket 被清空，同一帧里那张还挂在画面上的
    /// 二维码会立刻重新换票并再弹一次确认框，约每秒一次，用户根本关不掉。
    /// 只压这一个票号，主播刷新二维码就是新票号，照常触发。
    std::string m_rejectedTicket;
    /// 一次写两个字段（票据 + 换票得到的二维码地址），保证读方永远看不到
    /// 「lastTicket 已更新、lastQrCode 还是上一张码」的半成品状态。
    void setLastTicket(const std::string& ticket, const std::string& qrCode);
    /// 只写 lastTicket，不动 lastQrCode（BH3 分支没有 passportQrUrl）。
    void setLastTicket(const std::string& ticket);
    /// 加锁比较，替换裸的 `lastTicket == ticket` 判断。
    bool isSameLastTicket(const std::string& ticket) const;

    /// 这张票是否已经在上一轮确认流程里被处理过（取消/超时/已提交）。
    bool isRejectedTicket(const std::string& ticket) const;
    /// 加锁拷贝一份票据；网络请求必须用副本，不能持锁做 IO。
    std::string lastTicketSnapshot() const;
    /// 加锁拷贝一份二维码地址；同上。
    std::string lastQrCodeSnapshot() const;
    /// startScan() 里旧线程回收的等待上限（毫秒），超时则 terminate。
    static constexpr int kRestartJoinMs{ 6000 };

    // —— 换票失败记忆 / 在飞占位 ——
    //
    // 1.0.7 删掉了失败后的 stop()（为了不停流），但失败分支没有留下任何痕迹，
    // 于是同一张已经被服务端消费掉的票（retcode=-107）会被逐帧重新投出去：
    // decode 线程 60fps 产任务、mtx 一次只放行一个、失败立即 unlock，
    // 下一个 worker 马上补位 —— 一张死票能刷到每秒数次，永远停不下来，
    // 而用户的屏幕上只有一行行「二维码换票失败，继续识别…」。
    //
    // 这里把「失败」也记进状态：
    //   m_deadTicket  —— 最近一张判死的票（-106 过期 / -107 已使用）
    //   m_deadUntilMs —— 该票解禁的时刻（退避，避免同码位刷新时立刻又打）
    // 判死的票不再重投；换码或重新开始监视时由 startScan() 清空。
    std::string m_deadTicket;
    long long m_deadUntilMs{ 0 };
    /// 连续失败次数，用于指数退避；成功后清零。
    int m_failStreak{ 0 };
    static constexpr int kDeadTicketTtlMs{ 8000 };
    /// 网络类失败（非 -106/-107）的重试退避上限。
    static constexpr int kMaxBackoffMs{ 2000 };

    /// 这张票是否处于「判死且未到解禁时刻」。
    bool isDeadTicket(const std::string& ticket) const;
    /// 记一张票为终局失败，并按退避推进解禁时刻。
    void markTicketDead(const std::string& ticket);
    /// 记一次可重试失败（网络/服务异常），返回本次应等待的毫秒数。
    int noteTransientFailure();
    /// 退避状态清零（换票成功时调用）。
    void clearFailState();
    /// 新一轮开始时清空失败记忆。
    void clearDeadTicket();

    // —— 在飞占位：把网络 IO 挪出锁外 ——
    //
    // 原来 mtx 从「选票」一直持有到「换票 + 确认 + 发信号」全部结束。
    // 单次换票上限 6s；auto_login=1 时还要在锁内再串 scan+confirm 两次请求，
    // 上限变成 18s。这期间所有其它 worker 的 try_lock 全部失败 → 整帧丢弃，
    // 3 线程池的并行度归零，用户看到的就是「卡住不动」。
    // 改成：锁内只做「这张票有没有人在飞」的占位判断（微秒级），
    // 网络请求与确认全部在锁外完成，结果再回锁内登记。
    std::string m_inflightTicket;
    bool tryBeginInflight(const std::string& ticket);
    void endInflight();
};
