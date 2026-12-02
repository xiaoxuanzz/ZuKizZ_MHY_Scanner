// 换票失败记忆 / 退避 / 在飞占位的语义自检。
//
// 这几条逻辑是 1.0.7「同一张死票被逐帧重投」的修复核心，
// 但它们的正确性不该只靠「读代码觉得对」。这里把与 QRCodeForStream /
// QRCodeForScreen 里完全相同的实现抽出来跑一遍断言，
// 覆盖：判死命中、判死过期、退避递增、退避封顶、占位互斥、成功后清零。
//
// 独立编译，不依赖 Qt / OpenCV / cpr：
//   cl /EHsc /std:c++20 test_ticket_state.cpp /Fe:test_ticket_state.exe
//   test_ticket_state.exe

#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>

namespace test
{
// —— 与 QRCodeForStream / QRCodeForScreen 中实现保持一致 ——
struct TicketState
{
    mutable std::mutex m_ticketMtx;
    std::string m_deadTicket;
    long long m_deadUntilMs{ 0 };
    int m_failStreak{ 0 };
    std::string m_inflightTicket;
    static constexpr int kDeadTicketTtlMs{ 8000 };
    static constexpr int kMaxBackoffMs{ 2000 };

    static long long nowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    bool isDeadTicket(const std::string& ticket) const
    {
        std::lock_guard<std::mutex> lk(m_ticketMtx);
        if (m_deadTicket.empty() || m_deadTicket != ticket) return false;
        return nowMs() < m_deadUntilMs;
    }

    void markTicketDead(const std::string& ticket)
    {
        std::lock_guard<std::mutex> lk(m_ticketMtx);
        m_deadTicket = ticket;
        m_deadUntilMs = nowMs() + kDeadTicketTtlMs;
    }

    int noteTransientFailure()
    {
        std::lock_guard<std::mutex> lk(m_ticketMtx);
        m_failStreak = (m_failStreak < 6) ? (m_failStreak + 1) : 6;
        const int backoff = 150 * (1 << (m_failStreak - 1));
        return (backoff < kMaxBackoffMs) ? backoff : kMaxBackoffMs;
    }

    void clearFailState()
    {
        std::lock_guard<std::mutex> lk(m_ticketMtx);
        m_failStreak = 0;
        m_deadTicket.clear();
        m_deadUntilMs = 0;
    }

    bool tryBeginInflight(const std::string& ticket)
    {
        std::lock_guard<std::mutex> lk(m_ticketMtx);
        if (!m_inflightTicket.empty()) return false;
        m_inflightTicket = ticket;
        return true;
    }

    void endInflight()
    {
        std::lock_guard<std::mutex> lk(m_ticketMtx);
        m_inflightTicket.clear();
    }
};
}

static int g_fail = 0;
#define CHECK(cond, name) do { \
    if (cond) { std::printf("  PASS  %s\n", name); } \
    else { std::printf("  FAIL  %s  (line %d)\n", name, __LINE__); ++g_fail; } \
} while (0)

int main()
{
    std::printf("=== 换票状态自检 ===\n");

    // 1. 判死：命中、不串票
    {
        test::TicketState s;
        s.markTicketDead("TICKET_A");
        CHECK(s.isDeadTicket("TICKET_A"), "判死的票被识别（不再重投）");
        CHECK(!s.isDeadTicket("TICKET_B"), "别的票不受影响（主播刷新新码照常处理）");
        CHECK(!s.isDeadTicket(""), "空票不当成判死命中");
    }

    // 2. 判死会过期，过期后允许重试
    {
        test::TicketState s;
        s.markTicketDead("T");
        CHECK(s.isDeadTicket("T"), "刚判死 -> 命中");
        // 把解禁时间拨到过去，模拟 8 秒过去
        {
            std::lock_guard<std::mutex> lk(s.m_ticketMtx);
            s.m_deadUntilMs = test::TicketState::nowMs() - 1;
        }
        CHECK(!s.isDeadTicket("T"), "TTL 过期后允许重新尝试（用户刷新同码位）");
    }

    // 3. 退避：递增 + 封顶，绝不超过 kMaxBackoffMs
    {
        test::TicketState s;
        const int expect[] = { 150, 300, 600, 1200, 2000, 2000, 2000 };
        bool allOk = true;
        for (int i = 0; i < 7; ++i)
        {
            const int got = s.noteTransientFailure();
            if (got != expect[i]) { allOk = false; std::printf("     step %d got=%d expect=%d\n", i, got, expect[i]); }
        }
        CHECK(allOk, "退避 150->2000ms 递增并封顶（请求密度从 ~8/s 压到 ~0.5/s）");
    }

    // 4. 成功后清零：判死与退避都复位
    {
        test::TicketState s;
        s.markTicketDead("T");
        s.noteTransientFailure();
        s.noteTransientFailure();
        s.clearFailState();
        CHECK(!s.isDeadTicket("T"), "换票成功后判死记忆被清掉");
        CHECK(s.noteTransientFailure() == 150, "换票成功后退避从第一档重新开始");
    }

    // 5. 在飞占位：同一时刻只放一张票过去
    {
        test::TicketState s;
        CHECK(s.tryBeginInflight("A"), "第一张票拿到占位");
        CHECK(!s.tryBeginInflight("A"), "同一张票在飞时被挡住（不重复换票）");
        CHECK(!s.tryBeginInflight("B"), "不同票也不并发（避免 lastTicket/lastQrCode 串台）");
        s.endInflight();
        CHECK(s.tryBeginInflight("B"), "占位释放后可以继续");
        s.endInflight();
    }

    // 6. 复现原缺陷场景：不做负缓存时会发生什么
    {
        // 原实现：失败分支直接 return，不写任何状态。
        // 于是 isSameLastTicket / tryBeginInflight 都拦不住，逐帧重投。
        test::TicketState s;
        int attempts = 0;
        for (int frame = 0; frame < 60; ++frame)   // 模拟 1 秒 60 帧
        {
            const std::string ticket = "DEAD_TICKET";
            if (s.isDeadTicket(ticket)) continue;  // ← 修复后多出来的这一行
            if (!s.tryBeginInflight(ticket)) continue;
            ++attempts;                            // 这里代表一次 PandaScanQRCode 调用
            s.markTicketDead(ticket);              // ← 失败为终局时记死
            s.endInflight();
        }
        CHECK(attempts == 1, "1 秒 60 帧内，同一张死票只投 1 次（修复前是每帧 1 次）");
    }

    std::printf("=== %s ===\n", g_fail == 0 ? "ALL PASS" : "HAS FAILURES");
    return g_fail == 0 ? 0 : 1;
}
