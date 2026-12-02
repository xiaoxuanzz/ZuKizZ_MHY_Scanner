#pragma once

#include <functional>

#include <QMutex>
#include <QThread>

#ifdef __ANDROID__
#include <mutex>
#include <opencv2/opencv.hpp>
#endif

#include "ApiDefs.hpp"
#include "ConfigDate.h"
#include "ScannerBase.hpp"
#include "MhyApi.hpp"

class QRCodeForScreen final :
    public QThread,
    public ScannerBase
{
    Q_OBJECT
public:
    QRCodeForScreen(QObject* parent);
    ~QRCodeForScreen();
    Q_DISABLE_COPY_MOVE(QRCodeForScreen)

    void setLoginInfo(const std::string& uid, const std::string& token);
    void setLoginInfo(const std::string& uid, const std::string& token, const std::string& name);
    void setLoginInfo1(const std::string& uid, const std::string& stoken, const std::string& mid);
    void setServerType(const ServerType servertype);
    void continueLastLogin();
    void run();
    void stop();
    /// 停掉上一轮（若有）再启动新一轮。
    /// QThread::start() 对仍在运行的线程是空操作，上一轮还没退干净时
    /// 再点「监视屏幕」会被 Qt 静默丢弃 —— 界面显示已开始，实际没扫。
    bool startScan();

#ifdef __ANDROID__
    void processFrame(const cv::Mat& frame);
    void setConfirmCallback(std::function<void(int)> cb);
    void setResultCallback(std::function<void(int)> cb);
    bool isMonitoring() const { return m_stop.load(); }
#endif

signals:
    void loginResults(const ScanRet ret);
    void loginConfirm(const GameType gameType, bool b);
    /// 运行状态文本（「识别二维码中」「扫码失败，继续识别」…）。
    void statusText(const QString& text);

private:
    ConfigDate* m_config;
    void LoginOfficial();
    void LoginBH3BiliBili();
    std::atomic<bool> m_stop;
    std::string m_name;
    GameType m_gametype{ GameType::UNKNOW };
    ServerType servertype{};
    ScanRet ret{ ScanRet::UNKNOW };
    // 解码线程数。原来是 1：单线程要跑完 WeChatQRCode 的 detect + sr 两段网络，
    // 1280x720 实测 10~22ms 一帧，主循环 tryStart 很快就把它占满，池满即丢，
    // 于是抓帧再快也没用，实际扫描周期被钉在单线程解码吞吐上（200ms 的 DELAYED
    // 之外还有这一层，所以光调 DELAYED 没用）。
    // 改成 2 之后实测（1280x720、忙等抓帧）等效周期 10.2ms；再加到 4 提升很小
    // （同一份 CPU 摊薄），所以留 2。
    const int threadNumber{ 2 };
    /// 上一轮线程「优雅退出」的最长等待毫秒数（startScan 里用）。
    ///
    /// 超过这个时间上一轮还没退干净，就直接拒绝启动新一轮、返回 false 让 UI 提示
    /// 「请稍候」，绝不再调 QThread 的强杀接口：强杀会在任意指令边界把线程掐死，
    /// LoginOfficial / LoginBH3BiliBili 栈上的 QThreadPool 与 std::mutex 析构永不
    /// 执行，worker 线程和它的 QRScanner（4 个 caffe 模型）永久驻留，下一轮再叠
    /// 一层，最终在 WeChatQRCode::detectAndDecode 内部 UAF 崩 DEP
    /// （minidump 落在 opencv_world4.dll+0x168BF00 的 .rdata）。
    static constexpr int kGracefulJoinMs{ 3000 };

    // —— 票据状态（与 QRCodeForStream 对齐）——
    //
    // 原来这个类的 lastTicket / lastQrCode 是裸 std::string，worker 线程写、
    // UI 线程读、startScan() 在 UI 线程清，全程无同步 —— std::string 的
    // 赋值与读取并发是 UB。直播流那边早就收束到 m_ticketMtx + Snapshot 访问器，
    // 屏幕这边一直漏着。现在补上同样的一套。
    mutable std::mutex m_ticketMtx;
    std::string m_deadTicket;
    long long m_deadUntilMs{ 0 };
    int m_failStreak{ 0 };
    std::string m_inflightTicket;
    static constexpr int kDeadTicketTtlMs{ 8000 };
    static constexpr int kMaxBackoffMs{ 2000 };

    void setLastTicket(const std::string& ticket, const std::string& qrCode);
    void setLastTicket(const std::string& ticket);
    bool isSameLastTicket(const std::string& ticket) const;
    std::string lastTicketSnapshot() const;
    std::string lastQrCodeSnapshot() const;
    void clearLastTicketOnly();
    bool isDeadTicket(const std::string& ticket) const;
    void markTicketDead(const std::string& ticket);
    int noteTransientFailure();
    void clearFailState();
    void clearDeadTicket();
    bool tryBeginInflight(const std::string& ticket);
    void endInflight();

#ifdef __ANDROID__
    void processOfficialFrame(const std::string& str);
    void processBH3Frame(const std::string& str);
    std::function<void(int)> m_confirmCb;
    std::function<void(int)> m_resultCb;
    std::mutex m_frameMtx;
#endif
};
