// 验证 -100 降级后的判定：账号不再被判「失效」。
//
// 直接把 MhyApi.hpp 里真实的 CheckStokenState 编进来跑，
// 用 zukitest 的失效 token 打真实接口，断言结论是 Unknown（放行）而不是 Invalid（拦截）。
//
// 这一段测试的价值在于：它锁住的是「账号明明能用，却被自己的预检挡在门外」
// 这个具体的用户故障，而不只是「函数返回了某个枚举值」。

#include <cstdio>
#include <string>

#include "MhyApi.hpp"

int main()
{
    // 这两个值来自真实的 zukitest 账号配置；token 已失效，
    // 但恰恰是「失效 token」最能暴露 -100 是否被误判成 Invalid。
    const std::string stoken =
        "v2_SyjM-KLoGLSz2cBoh3n8PhnKEyM0q0eqj0odpQzXHM-ODAFFzHlwZNVf9cOuq_oCyxd2pVCp73QPkwEb6Rxiqz3ZxI9hKvaYv-oBvb1KdN8rsxONXK0FvvAH9aRSIkkRpilUY4ASJ-UaOA==.CAE=";
    const std::string mid = "0onwfq3adj_mhy";

    int fail = 0;

    // 1. 真实（已失效）token：结论必须是 Unknown，不能是 Invalid
    {
        const TokenState st = CheckStokenState(stoken, mid);
        const char* name = "Unknown";
        switch (st)
        {
        case TokenState::Valid: name = "Valid"; break;
        case TokenState::Invalid: name = "Invalid"; break;
        case TokenState::Unreachable: name = "Unreachable"; break;
        case TokenState::Unknown: name = "Unknown"; break;
        }
        std::printf("  真 token(-100) -> %s\n", name);
        if (st != TokenState::Unknown)
        {
            std::printf("  FAIL  期望 Unknown（放行），实际 %s\n", name);
            ++fail;
        }
        else
        {
            std::printf("  PASS  -100 降级为 Unknown，不再拦启动\n");
        }
    }

    // 2. 空 token / 空 mid：这才是真正该判失效的输入，必须仍是 Invalid
    {
        const TokenState st = CheckStokenState("", mid);
        std::printf("  空 token -> %s\n", st == TokenState::Invalid ? "Invalid" : "其它");
        if (st != TokenState::Invalid) { std::printf("  FAIL  空 token 应判 Invalid\n"); ++fail; }
        else { std::printf("  PASS  空 token 仍判 Invalid（本地可判，不必打网络）\n"); }
    }
    {
        const TokenState st = CheckStokenState(stoken, "");
        std::printf("  空 mid   -> %s\n", st == TokenState::Invalid ? "Invalid" : "其它");
        if (st != TokenState::Invalid) { std::printf("  FAIL  空 mid 应判 Invalid\n"); ++fail; }
        else { std::printf("  PASS  空 mid 仍判 Invalid\n"); }
    }

    // 3. MakeStokenCookie：v2 必须用 stoken_v2 这个 cookie 名
    {
        const std::string c1 = MakeStokenCookie("v2_abc", "m1");
        const std::string c2 = MakeStokenCookie("legacy_abc", "m2");
        std::printf("  v2 cookie     = %s\n", c1.c_str());
        std::printf("  legacy cookie = %s\n", c2.c_str());
        if (c1.rfind("stoken_v2=", 0) != 0) { std::printf("  FAIL  v2 token 必须以 stoken_v2= 开头\n"); ++fail; }
        else if (c2.rfind("stoken=", 0) != 0) { std::printf("  FAIL  老 token 必须用 stoken=\n"); ++fail; }
        else { std::printf("  PASS  cookie 名按 token 版本分流\n"); }
    }

    std::printf("=== %s ===\n", fail == 0 ? "ALL PASS" : "HAS FAILURES");
    return fail == 0 ? 0 : 1;
}
