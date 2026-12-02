// 端到端验证扫码登录链路：真 token 走 real passport 接口。
//
// 这不是模拟：真的调用 createQRLogin 建码、真的用 MakePassportCookie 生成的
// cookie 打 scanQRLogin 与 confirmQRLogin，断言 retcode==0。
//
// 用法：test_passport_live.exe <stoken> <mid>
//   不带参数则跳过网络部分（只跑本地断言），便于无凭据时也能编译验证。

#include <cstdio>
#include <string>
#include <thread>
#include <chrono>

#include "MhyApi.hpp"

static int g_fail = 0;
#define CHECK(cond, name) do { \
    if (cond) { std::printf("  PASS  %s\n", name); } \
    else { std::printf("  FAIL  %s  (line %d)\n", name, __LINE__); ++g_fail; } \
} while (0)

int main(int argc, char** argv)
{
    std::printf("=== 扫码登录链路端到端 ===\n");

    if (argc < 3)
    {
        std::printf("  (未提供 stoken/mid，跳过网络部分)\n");
        std::printf("  用法: test_passport_live.exe <stoken> <mid>\n");
        return 0;
    }

    const std::string stoken = argv[1];
    const std::string mid = argv[2];

    // 1. passport cookie 必须是 stoken= 开头
    const std::string cookie = MakePassportCookie(stoken, mid);
    std::printf("  cookie = %s...\n", cookie.substr(0, 16).c_str());
    CHECK(cookie.rfind("stoken=", 0) == 0, "passport cookie 用 stoken=");

    // 2. 真的建一个码
    std::string ticket, tokenTypes;
    {
        struct R { int retcode; std::string ticket; std::string tokenTypes; } r{};
        const auto res = cpr::Post(
            cpr::Url{ std::string(std::string_view(api::mhy::passport::create_qr_login)) },
            cpr::Body{ "{}" },
            cpr::Header{
                { "Content-Type", "application/json" },
                { "x-rpc-app_id", "dw9y09jqjpxc" },
                { "x-rpc-device_id", device_id } },
            cpr::ConnectTimeout{ 5000 },
            cpr::Timeout{ 10000 });
        const auto j = nlohmann::json::parse(res.text, nullptr, false);
        if (j.is_discarded() || !j.contains("data"))
        {
            std::printf("  FAIL  createQRLogin 响应异常: %s\n", res.text.substr(0, 120).c_str());
            return 1;
        }
        r.retcode = j.value("retcode", -1);
        r.ticket = j["data"].value("ticket", std::string{});
        const std::string url = j["data"].value("url", std::string{});
        const auto p = url.find("token_types=");
        if (p != std::string::npos)
        {
            auto e = url.find_first_of("&#", p);
            r.tokenTypes = url.substr(p + 12, e == std::string::npos ? std::string::npos : e - (p + 12));
        }
        std::printf("  createQRLogin rc=%d ticket=%s token_types=%s\n",
                    r.retcode, r.ticket.c_str(), r.tokenTypes.c_str());
        CHECK(r.retcode == 0 && !r.ticket.empty(), "createQRLogin 建码成功");
        ticket = r.ticket;
        tokenTypes = r.tokenTypes;
    }
    if (ticket.empty() || tokenTypes.empty()) { std::printf("=== 建码失败，后续跳过 ===\n"); return 1; }

    // 3. scanQRLogin（这一步以前恒返 -100）
    auto doPhase = [&](const char* tag, const std::string& url) -> int {
        const nlohmann::json body{
            { "ticket", ticket },
            { "token_types", nlohmann::json::array({ tokenTypes }) } };
        const auto res = cpr::Post(
            cpr::Url{ url },
            cpr::Body{ body.dump() },
            cpr::Header{
                { "Content-Type", "application/json" },
                { "x-rpc-app_id", "bll8iq97cem8" },
                { "x-rpc-device_id", device_id },
                { "Cookie", cookie } },
            cpr::ConnectTimeout{ 5000 },
            cpr::Timeout{ 10000 });
        const auto j = nlohmann::json::parse(res.text, nullptr, false);
        const int rc = j.is_discarded() ? -999 : j.value("retcode", -1);
        const std::string msg = j.is_discarded() ? "<bad json>" : j.value("message", std::string{});
        std::printf("  %-8s rc=%d msg=%s\n", tag, rc, msg.c_str());
        return rc;
    };

    const int scanRc = doPhase("scan", std::string(std::string_view(api::mhy::passport::scan_qr_login)));
    CHECK(scanRc == 0, "scanQRLogin retcode==0（修复前这里是 -100）");

    std::this_thread::sleep_for(std::chrono::milliseconds(800));

    const int confRc = doPhase("confirm", std::string(std::string_view(api::mhy::passport::confirm_qr_login)));
    CHECK(confRc == 0, "confirmQRLogin retcode==0");

    std::printf("=== %s ===\n", g_fail == 0 ? "ALL PASS" : "HAS FAILURES");
    return g_fail == 0 ? 0 : 1;
}
