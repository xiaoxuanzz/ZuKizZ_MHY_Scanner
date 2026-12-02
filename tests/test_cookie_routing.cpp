// 锁定「passport 与 takumi 两条链路要不同的 cookie 名」这个坑。
//
// 背景：我一度把两处统一成「v2 token -> stoken_v2」，结果把扫码登录改坏了 ——
//   panda scan retcode=0（换票成功）
//   passport scan retcode=-100 登录状态失效（确认失败）
// 用真实 ticket 打真接口才看清：
//   passport scanQRLogin   stoken_v2= -> -100 ；stoken= -> 0 OK
//   takumi  getGameToken   stoken=    -> -1   ；stoken_v2= -> -100（已无区分力）
//
// 这个测试锁的就是「MakePassportCookie 必须永远给 stoken=」这一条。
// 不需要网络：cookie 名是纯字符串构造，错了就是错了。

#include <cstdio>
#include <string>

#include "MhyApi.hpp"

static int g_fail = 0;
#define CHECK(cond, name) do { \
    if (cond) { std::printf("  PASS  %s\n", name); } \
    else { std::printf("  FAIL  %s  (line %d)\n", name, __LINE__); ++g_fail; } \
} while (0)

int main()
{
    // 真实 v2 token 的形状（前缀 v2_，尾部 .CAE=）
    const std::string v2 = "v2_5jLz1DWCQKfcwFliimS_mh8RQRpqQllGdmyNV2X5RteN4hgP"
                           "-n9vCjfzv5wqGc8NNTRi2h40bQx-p_u5dQFk_MOePmX_YGxLMaM"
                           "O_OFyC0zXV8F9CZ1FygQeaeKbdmgoX2nhwaXhuAzI-A==.CAE=";
    const std::string legacy = "abc123def456";
    const std::string mid = "0onwfq3adj_mhy";

    std::printf("=== cookie 名分流自检 ===\n");

    // 1. passport：无论 token 版本，键名恒为 stoken
    {
        const std::string c1 = MakePassportCookie(v2, mid);
        const std::string c2 = MakePassportCookie(legacy, mid);
        std::printf("  passport(v2)     = %s\n", c1.substr(0, 22).c_str());
        std::printf("  passport(legacy) = %s\n", c2.substr(0, 22).c_str());
        CHECK(c1.rfind("stoken=", 0) == 0, "passport 对 v2 token 必须用 stoken=");
        CHECK(c2.rfind("stoken=", 0) == 0, "passport 对老 token 也用 stoken=");
        CHECK(c1.find("stoken_v2=") == std::string::npos, "passport 绝不能出现 stoken_v2=");
        CHECK(c2.find("stoken_v2=") == std::string::npos, "passport 老 token 也不能出现 stoken_v2=");
        CHECK(c1.find("mid=" + mid) != std::string::npos, "passport cookie 必须带上 mid");
    }

    // 2. takumi：v2 走 stoken_v2，老 token 走 stoken
    {
        const std::string c1 = MakeStokenCookie(v2, mid);
        const std::string c2 = MakeStokenCookie(legacy, mid);
        std::printf("  takumi(v2)       = %s\n", c1.substr(0, 22).c_str());
        std::printf("  takumi(legacy)   = %s\n", c2.substr(0, 22).c_str());
        CHECK(c1.rfind("stoken_v2=", 0) == 0, "takumi 对 v2 token 用 stoken_v2=");
        CHECK(c2.rfind("stoken=", 0) == 0, "takumi 对老 token 用 stoken=");
    }

    // 3. 两个函数对同一个 v2 token 必须给出不同键名（这是本 bug 的核心）
    {
        const std::string p = MakePassportCookie(v2, mid);
        const std::string t = MakeStokenCookie(v2, mid);
        CHECK(p != t, "同一 v2 token：passport 与 takumi 的 cookie 名必须不同");
        std::printf("     passport = %s...\n", p.substr(0, 12).c_str());
        std::printf("     takumi   = %s...\n", t.substr(0, 12).c_str());
    }

    std::printf("=== %s ===\n", g_fail == 0 ? "ALL PASS" : "HAS FAILURES");
    return g_fail == 0 ? 0 : 1;
}
