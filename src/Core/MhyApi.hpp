#pragma once

#include "AppLog.hpp"

#include <string>
#include <string_view>
#include <format>
#include <random>
#include <sstream>
#include <optional>
#include <iostream>
#include <tuple>
#include <utility>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>

#include <nlohmann/json.hpp>
#include <cpr/cpr.h>

#include "ApiDefs.hpp"
#include "CreateUUID.hpp"
#include "CryptoKit.h"
#include "UtilString.hpp"
#include "TimeStamp.hpp"
#include "UrlQuery.hpp"

// 必须是 inline 而不是 static。
//
// static 在头文件里的语义是「每个 TU 一份」：本文件被 QRCodeForScreen.cpp /
// QRCodeForStream.cpp / WindowMain.cpp / WindowLogin.cpp 四个 TU 包含，于是
// 进程里同时存在 4 个不同 UUID。同一张二维码票据由「屏幕换票用的 device A」
// 换取、又由「passport 确认用的 device B」提交，服务端看到的是四个陌生设备
// 在轮番操作同一条登录流 —— 风控阈值直接被顶满，日志里也对不上号。
// C++17 的 inline 变量保证全进程唯一实例。
inline const std::string device_id{ CreateUUID::CreateUUID4() };
inline GameType loginType{ GameType::HonkaiStarRail };

[[nodiscard]] inline std::string DataSignAlgorithmVersionGen1()
{
    return "";
}

[[nodiscard]] inline std::string DataSignAlgorithmVersionGen2(const std::string_view body, const std::string_view query)
{
    const std::string time_now{ std::to_string(GetUnixTimeStampSeconds()) };
    std::random_device rd{};
    std::mt19937 gen{ rd() };
    int lower_bound{ 100001 };
    int upper_bound{ 200000 };
    std::uniform_int_distribution<int> dist(lower_bound, upper_bound);
    const std::string rand{ std::to_string(dist(gen)) };
    std::string m{ "salt=" + std::string(mihoyobbs_salt_x6) + "&t=" + time_now + "&r=" + rand + "&b=" + std::string(body) + "&q=" + std::string(query) };
    return time_now + "," + rand + "," + Md5(m);
}

inline std::string Encrypt(const std::string_view source)
{
    static constinit const char* PublicKey{
        "-----BEGIN PUBLIC KEY-----\n"
        "MIGfMA0GCSqGSIb3DQEBAQUAA4GNADCBiQKBgQDDvekdPMHN3AYhm/vktJT+YJr7"
        "cI5DcsNKqdsx5DZX0gDuWFuIjzdwButrIYPNmRJ1G8ybDIF7oDW2eEpm5sMbL9zs"
        "9ExXCdvqrn51qELbqj0XxtMTIpaCHFSI50PfPpTFV9Xt/hmyVwokoOXFlAEgCn+Q"
        "CgGs52bFoYMtyi+xEQIDAQAB\n"
        "-----END PUBLIC KEY-----"
    };
    return rsaEncrypt(source.data(), PublicKey);
}

inline cpr::Header GetRequestHeader()
{
    static cpr::Header headers{
        { "User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) miHoYoBBS/2.76.1" },
        { "Accept", "application/json" },
        { "x-rpc-app_id", "bll8iq97cem8" },
        { "x-rpc-app_version", "2.76.1" },
        { "x-rpc-client_type", "2" },
        { "x-rpc-device_id", device_id },
        { "x-rpc-device_name", "" },
        { "x-rpc-game_biz", "bbs_cn" },
        { "x-rpc-sdk_version", "2.16.0" }
    };
    return headers;
}

inline void WriteScannerLog(const std::string_view message)
{
    // 带毫秒时间戳。
    //
    // 原来是裸消息追加，同一秒里刷进来的几十行完全分不清先后 —— 排查
    // 「同一张废票被重投了多少次」时，只能数总行数、无法算频率，等于没记。
    // 现在每行形如 [22:56:29.137] panda scan: ...，可以直接统计时间窗。
    static std::mutex logMtx;
    std::lock_guard<std::mutex> lock(logMtx);
    std::ofstream file{ AppLog::GetExeDir() + "\\Config\\scanner.log", std::ios::app };
    if (file)
    {
        const auto now = std::chrono::system_clock::now();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count() % 1000;
        file << '[' << AppLog::NowStr("%H:%M:%S") << '.' << std::setfill('0') << std::setw(3) << ms << "] "
             << message << '\n';
    }
}

// stoken 的 cookie 名 —— 不同接口要的不是同一个名字，别图省事统一。
//
// 【2026-11-28 实测，血泪教训】
// 我一开始把两处都统一成「v2 token 用 stoken_v2」，结果把 passport 登录改坏了：
// 换票成功、点确认却一直「登录状态失效」。用真实 ticket 打真接口对比：
//
//   passport scanQRLogin / confirmQRLogin
//     Cookie: stoken_v2=<v2 token>;mid=<mid>  -> retcode=-100 登录状态失效
//     Cookie: stoken=<v2 token>;mid=<mid>     -> retcode=0   OK      ← 正确
//
//   auth getGameToken（另一条，不在这条登录链路上）
//     Cookie: stoken=<v2 token>;mid=<mid>     -> retcode=-1  decode err
//     Cookie: stoken_v2=<v2 token>;mid=<mid>  -> retcode=-100（已失去区分力）
//
// 也就是说：passport 无论 token 是 v1 还是 v2，cookie 键名都叫 stoken；
// 只有 takumi 那几条 auth 接口才按版本分流。所以这里必须给两个入口，
// 调用点按目标接口选，不能只有一个「统一」函数。
[[nodiscard]] inline std::string MakeStokenCookie(const std::string_view stoken, const std::string_view mid)
{
    const char* name = stoken.starts_with("v2_") ? "stoken_v2" : "stoken";
    return std::string(name) + "=" + std::string(stoken) + ";mid=" + std::string(mid);
}

// passport 系列接口（scanQRLogin / confirmQRLogin）专用：键名恒为 stoken。
// 这是扫码登录能不能确认成功的决定项，改名前先看上面那段实测。
[[nodiscard]] inline std::string MakePassportCookie(const std::string_view stoken, const std::string_view mid)
{
    return "stoken=" + std::string(stoken) + ";mid=" + std::string(mid);
}

inline std::tuple<int, std::string, std::string> GetLoginQrcodeUrl()
{
    auto res = cpr::Post(
        cpr::Url{ api::mhy::passport::create_qr_login },
        cpr::Header{
            { "Content-Type", "application/json" },
            { "x-rpc-app_id", "dw9y09jqjpxc" },
            { "x-rpc-device_id", device_id },
        },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    // 非抛出版解析：超时后 text 为空，抛出版会直接抛 parse_error，
    // 而这里跑在登录窗的线程池任务里，没人接就变成进程退出。
    auto data = nlohmann::json::parse(res.text, nullptr, false);
    if (data.is_discarded() || !data.is_object() || !data.contains("data"))
    {
        APPLOG_WARN("GetLoginQrcodeUrl: unusable response, http=" +
                    std::to_string(res.status_code) +
                    " error=" + (res.error ? res.error.message : "none"));
        return { -1, {}, {} };
    }
    const auto& d = data["data"];
    std::string ticket = d.value("ticket", std::string{});
    std::string qrcodeUrl = d.value("url", std::string{});
    if (ticket.empty())
    {
        APPLOG_WARN("GetLoginQrcodeUrl: no ticket in response");
        return { -1, {}, {} };
    }
    return { 0, qrcodeUrl, ticket };
}

inline std::tuple<LoginQRCodeState, std::string, std::string, std::string> GetQRCodeState(
    const std::string_view ticket)
{
    const auto response = cpr::Post(
        cpr::Url{ api::mhy::passport::query_qr_login_status },
        cpr::Body{ nlohmann::json{ { "ticket", ticket } }.dump() },
        cpr::Header{
            { "Content-Type", "application/json" },
            { "x-rpc-app_id", "dw9y09jqjpxc" },
            { "x-rpc-device_id", device_id },
        },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    // 同上：轮询每 1-2 秒一次，任何一次空 body 抛上来都会终止整个扫码线程。
    const auto data = nlohmann::json::parse(response.text, nullptr, false);
    if (data.is_discarded() || !data.is_object())
    {
        APPLOG_WARN("GetQRCodeState: unusable response, http=" +
                    std::to_string(response.status_code) +
                    " error=" + (response.error ? response.error.message : "none"));
        return { LoginQRCodeState::Expired, {}, {}, {} };
    }

    // value() 只在对象上安全：键在但值是字符串/数组时同样会抛 type_error。
    if (data.value("retcode", -1) != 0 || !data.contains("data") || !data["data"].is_object())
        return { LoginQRCodeState::Expired, {}, {}, {} };

    static const std::unordered_map<std::string, LoginQRCodeState> stateMap{
        { "Created", LoginQRCodeState::Init },
        { "Scanned", LoginQRCodeState::Scanned },
        { "Confirmed", LoginQRCodeState::Confirmed },
    };

    const auto stat = data["data"].value("status", std::string{});
    const auto it = stateMap.find(stat);

    if (it == stateMap.end())
        return { LoginQRCodeState::Expired, {}, {}, {} };

    if (it->second == LoginQRCodeState::Confirmed)
    {
        // Confirmed 是扫码的最后一步，字段缺失时宁可退回 Expired 让用户重扫，
        // 也不能让 .get<> 抛出去 —— 那会让程序在「登录成功」的瞬间退出。
        const auto& d = data["data"];
        // 用具名空对象兜底而不是三元表达式：三元的结果是临时值，靠生命周期延长
        // 才成立，读代码的人第一眼会怀疑悬垂引用。
        const nlohmann::json emptyArray = nlohmann::json::array();
        const nlohmann::json emptyObject = nlohmann::json::object();
        const nlohmann::json& tokens = d.contains("tokens") ? d["tokens"] : emptyArray;
        const nlohmann::json& userInfo = d.contains("user_info") ? d["user_info"] : emptyObject;
        if (!tokens.is_array() || tokens.empty() || !tokens[0].is_object())
        {
            APPLOG_WARN("GetQRCodeState: confirmed without token");
            return { LoginQRCodeState::Expired, {}, {}, {} };
        }

        const std::string token = tokens[0].value("token", std::string{});
        const std::string mid = userInfo.value("mid", std::string{});
        const std::string aid = userInfo.value("aid", std::string{});
        if (token.empty() || mid.empty())
        {
            APPLOG_WARN("GetQRCodeState: confirmed with empty token/mid");
            return { LoginQRCodeState::Expired, {}, {}, {} };
        }
        return { LoginQRCodeState::Confirmed, token, mid, aid };
    }

    return { it->second, {}, {}, {} };
}

inline std::string getMysUserName(const std::string_view uid)
{
    static constexpr std::string_view url = api::mhy::mys::userinfo;
    const auto response = cpr::Get(
        cpr::Url{ std::format("{}?uid={}", url, uid) },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });
    if (response.error || response.status_code != 200 || response.text.empty())
    {
        APPLOG_WARN("getMysUserName: request failed, http=" +
                    std::to_string(response.status_code) +
                    " error=" + (response.error ? response.error.message : "none"));
        return {};
    }

    const auto data = nlohmann::json::parse(response.text, nullptr, false);
    if (data.is_discarded())
    {
        APPLOG_WARN("getMysUserName: invalid json");
        return {};
    }
    // 昵称只是展示用：字段缺失/类型不对就当没取到，别让 const operator[]
    // 抛 out_of_range 把登录流程打断。
    if (!data.is_object() || !data.contains("data") || !data["data"].is_object())
        return {};
    const auto& userInfo = data["data"];
    if (!userInfo.contains("user_info") || !userInfo["user_info"].is_object())
        return {};
    return userInfo["user_info"].value("nickname", std::string{});
}

inline std::tuple<int, std::string, std::string> GetStokenByGameToken(
    const std::string_view uid,
    const std::string_view game_token)
{
    const auto response = cpr::Post(
        cpr::Url{ api::mhy::takumi::game_token_stoken },
        cpr::Body{ nlohmann::json{ { "account_id", std::stoi(uid.data()) }, { "game_token", game_token } }.dump() },
        GetRequestHeader(),
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    const auto j = nlohmann::json::parse(response.text, nullptr, false);
    if (j.is_discarded() || !j.is_object())
    {
        APPLOG_WARN("GetStokenByGameToken: unusable response, http=" +
                    std::to_string(response.status_code) +
                    " error=" + (response.error ? response.error.message : "none"));
        return { -1, {}, {} };
    }

    const int retcode = j.value("retcode", -1);

    if (retcode != 0 || !j.contains("data"))
        return { retcode, {}, {} };

    const auto& d = j["data"];
    if (!d.contains("user_info") || !d["user_info"].is_object() ||
        !d.contains("token") || !d["token"].is_object())
        return { -1, {}, {} };

    return { 0,
             d["user_info"].value("mid", std::string{}),
             d["token"].value("token", std::string{}) };
}

inline std::tuple<int, std::string> GetGameTokenByStoken(
    const std::string_view stoken,
    const std::string_view mid)
{
    auto parseResponse = [](const cpr::Response& response) -> std::tuple<int, std::string> {
        if (response.error || response.status_code != 200 || response.text.empty())
        {
            return { -1, {} };
        }

        const auto j = nlohmann::json::parse(response.text, nullptr, false);
        if (j.is_discarded())
        {
            return { -1, {} };
        }

        const int retcode = j.value("retcode", -1);
        if (retcode != 0)
        {
            return { retcode, {} };
        }

        // 换票结果直接决定后面能不能登录，取不到就按失败返回，
        // 让上层走「重新登录」而不是收到一个被异常打断的栈。
        if (!j.is_object() || !j.contains("data") || !j["data"].is_object())
        {
            return { -1, {} };
        }
        return { 0, j["data"].value("game_token", std::string{}) };
    };

    auto requestByCookie = [&](const std::string_view tokenName) {
        const std::string cookie = std::string(tokenName) + "=" + std::string(stoken) + "; mid=" + std::string(mid);
        // 这条请求属于账号自检链，启动后紧接着就会跑；libcurl 默认没有超时，
        // 线路被墙或 DNS 挂起时线程会一直挂着，线程池的槽位就再也回不来。
        const auto response = cpr::Get(
            cpr::Url{ api::mhy::takumi::game_token },
            cpr::Header{ { "Cookie", cookie } },
            cpr::ConnectTimeout{ 3000 },
            cpr::Timeout{ 6000 });
        return parseResponse(response);
    };

    std::tuple<int, std::string> lastError{ -1, {} };

    // Current SToken v2 credentials are verified from Cookie instead of query parameters.
    if (stoken.starts_with("v2_"))
    {
        auto result = requestByCookie("stoken_v2");
        if (std::get<0>(result) == 0)
        {
            return result;
        }
        lastError = std::move(result);
    }

    auto cookieResult = requestByCookie("stoken");
    if (std::get<0>(cookieResult) == 0)
    {
        return cookieResult;
    }
    if (std::get<0>(lastError) == -1 || std::get<0>(cookieResult) != -1)
    {
        lastError = std::move(cookieResult);
    }

    // 同上：老式 stoken 走 query 参数的兜底路径也必须自带超时
    const auto response = cpr::Get(
        cpr::Url{ api::mhy::takumi::game_token },
        cpr::Parameters{
            { "stoken", stoken.data() },
            { "mid", mid.data() } },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    auto queryResult = parseResponse(response);
    if (std::get<0>(queryResult) == 0)
    {
        return queryResult;
    }

    return std::get<0>(lastError) != -1 ? lastError : queryResult;
}

// 账号 token 的校验结论必须分态。
// 以前这里只有 bool：服务器说「token 失效」和「这台机器根本连不上服务器」
// 都返回 false，上层于是把两种情况一起刷成红字「失效」。
//
// 2026-11 的第二个坑：米哈游把 /auth/api/getCookieAccountInfoBySToken 这条
// 老调用路径关了 —— 真 token 打过去恒返回
//   retcode=-464 "请使用最新版本产品/链接以获得更佳体验，或前往user.mihoyo.com完成操作"
// 而只要把 token 改一个字符、截断一半、或把 mid 换成假的，就立刻变回 -100。
// 也就是说 -464 恰恰是「这 token 是真的、但这接口不给你查」的信号。
// 旧代码把所有 retcode!=0 当成失效，于是每一个账号（包括刚扫码添加的）
// 一进程序就是红字「失效」，跟账号本身毫无关系。
//
// 现在的判定分两层：
//   1. getCookieAccountInfoBySToken —— 只采信它的 0（有效）；-464 及其它码
//      一律不作数，交给第二层。
//   2. getGameToken —— 也只剩 0 可信，其余（包括 -100）都不判失效。
//
// 【2026-11-28 更正】
// 本条注释原来写着「实测：真 token 永远拿不到 -100，只有假 token 才拿 -100，
// 所以 -100 是唯一可信的失效判据」。这个结论已经被实测推翻：
//   真 v2 token + 正确 cookie 名 -> -100
//   全 A 构造的假 token          -> -100（响应原文完全一致）
//   完全不带 Cookie 头           -> -100（响应原文完全一致）
// 三者无法区分，说明 -100 已经从「鉴权层拒绝」退化成「这条老路径不给结论」。
// 服务端各项指标正常（HTTP 200 / X-Powered-By: takumi / 有 X-Trace-Id），
// 换票端点与 passport 建码端点同时段都正常返回，所以是接口判断力失效，
// 不是断网、不是账号被封。据此把 -100 降级为 Unknown（放行），不再拦启动。
enum class TokenState
{
    Valid,        // 鉴权层放行（retcode==0，或拿到业务错误码）
    Invalid,      // 服务器明确答复「登录状态失效」。
                  // 注意：-100 从 2026-11-28 起不再归入这一类（不具备区分力，
                  // 详见 CheckStokenState 里的实测记录）。目前没有接口能可靠
                  // 给出这个结论，所以实际上不会有调用点返回 Invalid。
    Unreachable,  // 没拿到可用响应（断网/超时/DNS/劫持页/坏 JSON），无从判断
    Unknown       // 拿到了响应，但服务器没给出可判定结论（接口下线/参数不认）
};

namespace detail
{
    // 一次 GET，返回 (retcode, 是否拿到可解析响应)。
    // httpOk=false 表示没能和服务器说上话（网络层失败），此时 retcode 无意义。
    // url 取 string_view：端点常量是 compile_string<N>，它只提供到 string_view 的
    // 隐式转换（到 std::string 的那条是 explicit），用 std::string 形参会编不过。
    inline std::pair<int, bool> QueryRetcode(
        const std::string_view url,
        const cpr::Header& header,
        const char* tag)
    {
        const std::string urlStr{ url };
        // 显式给出连接/总超时：这是启动后立刻执行的账号状态自检，libcurl 默认无限期
        // 等待，网络被墙或 DNS 挂起时线程池任务永远不返回，界面上就是账号区卡死。
        const auto response = cpr::Get(
            cpr::Url{ urlStr },
            header,
            cpr::ConnectTimeout{ 3000 },
            cpr::Timeout{ 6000 });

        // 这一支是「没能和服务器说上话」，不是「服务器说 token 坏了」。
        if (response.error || response.status_code != 200 || response.text.empty())
        {
            APPLOG_WARN(std::string("check stoken: ") + tag + " request failed, url=" + urlStr +
                        " http=" + std::to_string(response.status_code) +
                        " error=" + (response.error ? response.error.message : "none"));
            WriteScannerLog(std::string("check stoken: ") + tag + " unreachable http=" +
                            std::to_string(response.status_code));
            return { -1, false };
        }

        const auto j = nlohmann::json::parse(response.text, nullptr, false);
        if (j.is_discarded())
        {
            // 200 但内容不是 JSON：多半是运营商劫持页 / 风控验证页。
            WriteScannerLog(std::string("check stoken: ") + tag + " unreachable, invalid json");
            return { -1, false };
        }

        const int retcode = j.value("retcode", -1);
        WriteScannerLog(std::string("check stoken: ") + tag + " retcode=" + std::to_string(retcode));
        return { retcode, true };
    }
}

inline TokenState CheckStokenState(const std::string_view stoken, const std::string_view mid)
{
    if (stoken.empty() || mid.empty())
    {
        WriteScannerLog("check stoken: empty stoken or mid");
        return TokenState::Invalid;
    }

    // 同 token+mid 的判定结果在 5 分钟内复用。
    //
    // 这个函数挂在「点开始」的处理链上，用户连着点几次就会串行跑几遍；
    // 每遍最坏 6s（两层各 3s 连接 + 6s 总超时），点七次就是四十多秒的空白等待，
    // 而 token 在这几十秒里不可能自己变。判定结论缓存住，重复点击只走一次网络。
    struct CacheEntry
    {
        TokenState state{ TokenState::Unreachable };
        std::chrono::steady_clock::time_point at{};
    };
    static std::mutex cacheMtx;
    static std::map<std::string, CacheEntry> cache;

    const std::string cacheKey = std::string(stoken) + "#" + std::string(mid);
    {
        std::lock_guard<std::mutex> lk(cacheMtx);
        auto it = cache.find(cacheKey);
        if (it != cache.end() &&
            std::chrono::steady_clock::now() - it->second.at < std::chrono::minutes(5))
        {
            // 只缓存「有结论」的判定；网络异常不缓存，否则一次断网会被记五分钟。
            if (it->second.state == TokenState::Valid || it->second.state == TokenState::Invalid)
                return it->second.state;
        }
    }

    auto remember = [&](TokenState s) {
        std::lock_guard<std::mutex> lk(cacheMtx);
        cache[cacheKey] = CacheEntry{ s, std::chrono::steady_clock::now() };
        return s;
    };

    // v2 token 换用 stoken_v2 这个 cookie 名。老版本这里死写 "stoken="，
    // 于是 v2 用户在账号自检里必然拿到 -1，白跑两次请求。
    const std::string cookie = MakeStokenCookie(stoken, mid);
    const cpr::Header header{
        { "Accept", "application/json" },
        { "Cookie", cookie } };

    // ---- 第一层：老的账号信息接口。只采信 0 ----
    // v2 token 直接跳过这一层：该接口对本仓实测恒返 -464（接口已废弃），
    // 每次点开始都白烧一次 3~6s 的连接，没有任何信息量。
    const bool skipCookieInfo = stoken.starts_with("v2_");
    bool infoReachable = false;
    if (!skipCookieInfo)
    {
        const auto [infoCode, reachable] = detail::QueryRetcode(
            api::mhy::takumi::cookie_account_info, header, "cookieInfo");
        infoReachable = reachable;
        if (infoReachable)
        {
            if (infoCode == 0) return remember(TokenState::Valid);
            // -100 不在这里判失效：见下面第二层末尾的长注释，
            // 2026-11-28 起这条接口的 -100 已经不具备区分力。
            WriteScannerLog("check stoken: cookieInfo inconclusive (" + std::to_string(infoCode) +
                            "), falling back to gameToken");
        }
    }

    // ---- 第二层：真正做 token 校验的接口 ----
    const auto [gameCode, gameReachable] = detail::QueryRetcode(
        api::mhy::takumi::game_token, header, "gameToken");
    if (!gameReachable)
    {
        // 两层都没说上话才算「无法判断」；第一层说上话但没结论时，这里断网
        // 也只能报无法判断，不能反过来判失效。
        return infoReachable ? TokenState::Unknown : TokenState::Unreachable;
    }

    if (gameCode == 0) return remember(TokenState::Valid);

    // -100 在这里也不再判「失效」了 —— 这是 2026-11-28 的实测结论，
    // 推翻了本函数原来注释里「真 token 永远拿不到 -100」的记录。
    //
    // 实测（同一台机器、同一时段、连续 3 次无波动）：
    //   真 v2 token + 正确 cookie 名  -> retcode=-100 "登录状态失效"
    //   故意构造的全 A 假 token       -> retcode=-100 原文一字不差
    //   完全不带任何 Cookie 头        -> retcode=-100 还是一字不差
    // 三种输入的响应完全无法区分，说明 -100 在这条接口上已经从
    // 「鉴权层拒绝了这个 token」退化成了「这条老调用路径不给你结论」。
    // 服务端仍在正常应答（HTTP 200、X-Powered-By: takumi、有 X-Trace-Id），
    // 所以是接口行为变了，不是网络问题，也不是账号被封。
    //
    // 继续把 -100 判成 Invalid 的后果很重：WindowMain 拿到 Invalid 会直接
    // Q_EMIT AccountError 并 return，用户连「监视」都点不了 —— 账号明明能用，
    // 却被自己的预检挡在门外。所以降级成 Unknown（无结论，放行），
    // 让真正的换票 / 登录环节去暴露问题：那里失败会有明确的 retcode 和文案。
    if (gameCode == -100) return TokenState::Unknown;

    // 走到这里说明：请求已经穿过鉴权层，服务器开始处理业务了，只是业务
    // 本身失败（缺参数 / 限流 / 解码失败 / 接口下线）。这代表 token 大概率是真的。
    return TokenState::Valid;
}

// 只要「能用 / 不能用」这一个结论的老接口，行为保持不变：三态里只有 Valid 算通过。
// 用它当「能不能开始监视」的闸门是对的（宁可拦住也别带着坏 token 去扫），
// 但拿它去渲染状态列就会把网络故障画成账号失效 —— 那类地方改用
// CheckStokenState 做三态判断。
inline bool CheckStokenValid(const std::string_view stoken, const std::string_view mid)
{
    return CheckStokenState(stoken, mid) == TokenState::Valid;
}

// 换票结果：必须把 retcode 一起带出去。
//
// 原来只返回 passport_qr_url（字符串），调用方唯一能判断的就是「空 = 失败」，
// 于是 -107（二维码已被使用）和「网络超时」被当成了同一件事，都走同一条
// 「换票失败，继续识别」的重试路径。实际上 -107/-106 是终局状态：这张票
// 已经被消费或过期，重试一万次也不会成，只会把风控喂饱。把码带出去，
// 让调用方按码分流（终局 → 判死换票；其它 → 退避重试）。
struct PandaScanResult
{
    int retcode{ -1 };
    std::string passportQrUrl{};
    std::string message{};

    [[nodiscard]] bool ok() const { return retcode == 0 && !passportQrUrl.empty(); }
    // 这批码的含义是「这张票本身没救了」，不是网络问题。
    [[nodiscard]] bool terminal() const { return retcode == -106 || retcode == -107; }
};

inline PandaScanResult PandaScanQRCode(
    const std::string_view url,
    const std::string_view ticket,
    const GameType gameType)
{
    PandaScanResult result;
    if (url.empty() || ticket.empty())
    {
        WriteScannerLog("panda scan: missing url or ticket");
        return result;
    }

    const nlohmann::json body{
        { "passport_app_id", "bll8iq97cem8" },
        { "ticket", ticket },
        { "app_id", static_cast<int>(gameType) },
        { "device", device_id },
        { "ts", GetUnixTimeStampSeconds() }
    };

    const auto response = cpr::Post(
        cpr::Url{ std::string(url) },
        cpr::Body{ body.dump() },
        cpr::Header{
            { "Content-Type", "application/json" },
            { "x-rpc-app_id", "bll8iq97cem8" },
            { "x-rpc-device_id", device_id } },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    if (response.error || response.status_code != 200 || response.text.empty())
    {
        WriteScannerLog("panda scan: http=" + std::to_string(response.status_code));
        return result;
    }

    const auto j = nlohmann::json::parse(response.text, nullptr, false);
    if (j.is_discarded() || !j.is_object())
    {
        WriteScannerLog("panda scan: invalid json");
        return result;
    }

    result.retcode = j.value("retcode", -1);
    result.message = j.value("message", std::string{});
    // 用 value() 而不是 get<>：字段类型被服务端改成 null/数字时 get<> 会抛，
    // 这里只是拿一个可选的跳转地址，取不到就当没有。
    result.passportQrUrl = (j.contains("data") && j["data"].is_object())
                               ? j["data"].value("passport_qr_url", std::string{})
                               : std::string{};
    WriteScannerLog("panda scan: app_id=" + std::to_string(static_cast<int>(gameType)) +
                    " retcode=" + std::to_string(result.retcode) +
                    " message=" + result.message +
                    " has_passport_url=" + std::to_string(!result.passportQrUrl.empty()));

    return result;
}

[[nodiscard]] inline std::string getPassportQRParam(const std::string_view qrCode, const std::string_view key, const std::string_view terminators)
{
    const std::string needle = std::string(key) + "=";
    const auto begin = qrCode.find(needle);
    if (begin == std::string_view::npos)
    {
        return {};
    }

    const auto valueBegin = begin + needle.size();
    auto valueEnd = qrCode.find_first_of(terminators, valueBegin);
    if (valueEnd == std::string_view::npos)
    {
        valueEnd = qrCode.size();
    }

    return std::string(qrCode.substr(valueBegin, valueEnd - valueBegin));
}

inline bool PassportQRCodeLogin(
    const std::string_view qrCode,
    const std::string_view stoken,
    const std::string_view mid,
    const bool confirm)
{
    const std::string ticket = getPassportQRParam(qrCode, "tk", "&");
    const std::string tokenTypes = getPassportQRParam(qrCode, "token_types", "#");
    if (ticket.empty() || tokenTypes.empty())
    {
        WriteScannerLog(std::string(confirm ? "passport confirm" : "passport scan") + ": missing qr params");
        return false;
    }

    // passport 系列接口的 cookie 键名恒为 stoken —— 不管 token 是不是 v2 前缀。
    //
    // 我一度把这里改成 MakeStokenCookie（v2 token -> stoken_v2），理由是
    // 「别处 getGameToken 就是这么分的」。结果直接把登录改坏了：
    // 换票 retcode=0 成功，点确认却恒返 -100「登录状态失效」。
    // 用真实 ticket 打真接口对比才看清两条链路各要各的名字：
    //   passport scanQRLogin  stoken_v2= -> -100 ；stoken= -> 0 OK
    //   takumi getGameToken   stoken=    -> -1   ；stoken_v2= -> -100（已无区分力）
    // 最原始的参考实现（MHY_Scanner2-main/src/Core/MhyApi.hpp:352）也是
    // "stoken=" 死写，方向本来就对，是我改错了。
    const std::string cookie = MakePassportCookie(stoken, mid);
    const nlohmann::json body{
        { "ticket", ticket },
        { "token_types", nlohmann::json::array({ tokenTypes }) }
    };
    const std::string url = confirm ?
        std::string(std::string_view(api::mhy::passport::confirm_qr_login)) :
        std::string(std::string_view(api::mhy::passport::scan_qr_login));
    const auto response = cpr::Post(
        cpr::Url{ url },
        cpr::Body{ body.dump() },
        cpr::Header{
            { "Content-Type", "application/json" },
            { "x-rpc-app_id", "bll8iq97cem8" },
            { "x-rpc-device_id", device_id },
            { "Cookie", cookie } },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    const std::string phase = confirm ? "passport confirm" : "passport scan";
    if (response.error || response.status_code != 200 || response.text.empty())
    {
        WriteScannerLog(phase + ": http=" + std::to_string(response.status_code));
        return false;
    }

    const auto j = nlohmann::json::parse(response.text, nullptr, false);
    if (j.is_discarded())
    {
        WriteScannerLog(phase + ": invalid json");
        return false;
    }

    const int retcode = j.value("retcode", -1);
    WriteScannerLog(phase + ": retcode=" + std::to_string(retcode) +
                    " message=" + j.value("message", std::string{}));
    return retcode == 0;
}

inline bool ScanPassportQRLogin(
    const std::string_view qrCode,
    const std::string_view stoken,
    const std::string_view mid)
{
    return PassportQRCodeLogin(qrCode, stoken, mid, false);
}

inline bool ConfirmPassportQRLogin(
    const std::string_view qrCode,
    const std::string_view stoken,
    const std::string_view mid)
{
    return PassportQRCodeLogin(qrCode, stoken, mid, true);
}

inline std::tuple<int, GeetestData> CreateLoginCaptcha(
    const std::string_view mobile,
    const std::string_view aigis = "")
{
    const std::string body{ nlohmann::json{
        { "area_code", Encrypt("+86") },
        { "mobile", Encrypt(mobile) } }
                                .dump() };
    cpr::Header reqHeaders{ GetRequestHeader() };
    reqHeaders["DS"] = DataSignAlgorithmVersionGen2(body, "");
    if (!aigis.empty())
        reqHeaders["X-Rpc-Aigis"] = aigis;
    const auto response = cpr::Post(
        cpr::Url{ api::mhy::passport::login_by_mobile_captcha },
        cpr::Body{ body },
        cpr::Header{ reqHeaders },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    const auto j = nlohmann::json::parse(response.text, nullptr, false);
    if (j.is_discarded() || !j.is_object())
    {
        APPLOG_WARN("CreateLoginCaptcha: unusable response, http=" +
                    std::to_string(response.status_code) +
                    " error=" + (response.error ? response.error.message : "none"));
        return { -1, {} };
    }

    const int retcode = j.value("retcode", -1);
    GeetestData result{};
    if (retcode == 0)
    {
        result.action_type = (j.contains("data") && j["data"].is_object())
                                 ? j["data"].value("action_type", std::string{})
                                 : std::string{};
        return { retcode, result };
    }
    if (retcode == -3101)
    {
        const auto it = response.header.find("X-Rpc-Aigis");
        if (it != response.header.end())
        {
            // 极验的 payload 是服务器拼的，字段缺失/截断都属正常情况，
            // 一律按「这次没拿到验证码」处理，不要把登录窗打断。
            const auto aigisJson = nlohmann::json::parse(it->second, nullptr, false);
            const auto captchaRaw = (aigisJson.is_object() && aigisJson.contains("data") &&
                                     aigisJson["data"].is_string())
                                        ? aigisJson["data"].get<std::string>()
                                        : std::string{};
            const auto captchaJson = nlohmann::json::parse(captchaRaw, nullptr, false);
            if (aigisJson.is_object() && captchaJson.is_object())
            {
                result.session_id = aigisJson.value("session_id", std::string{});
                result.mmt_type = aigisJson.value("mmt_type", 0);
                result.gt = captchaJson.value("gt", std::string{});
                result.challenge = captchaJson.value("challenge", std::string{});
                result.GeeTestType = ServerType::Official;
            }
        }
    }
    return { retcode, result };
}

inline auto LoginByMobileCaptcha(const std::string_view actionType, const std::string_view mobile, const std::string_view captcha, const std::string_view aigis = "")
{
    struct
    {
        int retcode{};
        struct
        {
            std::string V2Token{};
            std::string aid{};
            std::string mid{};
        } data;
    } result;
#if 0
	const std::string RequestBody{ std::format(R"({{"area_code":"{}","action_type":"{}","captcha":"{}","mobile":"{}"}})", Encrypt("+86"), actionType, captcha, Encrypt(mobile)) };
    std::map<std::string, std::string> headers{ GetRequestHeader() };
    headers["DS"] = DataSignAlgorithmVersionGen2(RequestBody, "");
    if (!aigis.empty())
    {
        headers["X-Rpc-Aigis"] = aigis;
    }
    HttpClient h;
    std::string s;
    h.PostRequest(s, URL_LoginByMobileCaptcha, RequestBody, headers);
    //std::cout << s << std::endl;
    json::Json j{};
    j.parse(s);
    result.retcode = j["retcode"];
    if (result.retcode == -3205)
    {
        return result;
    }
    else if (result.retcode == 0)
    {
        result.data.V2Token = j["data"]["token"]["token"];
        result.data.aid = j["data"]["user_info"]["aid"];
        result.data.mid = j["data"]["user_info"]["mid"];
    }
#endif
    return result;
}

inline bool ScanQRLogin(const std::string_view url, const std::string_view ticket, GameType gameType)
{
    const auto response = cpr::Post(
        cpr::Url{ url },
        cpr::Body{ nlohmann::json{
            { "app_id", static_cast<int>(gameType) },
            { "device", device_id },
            { "ticket", ticket } }
                       .dump() },
        cpr::Header{ { "Content-Type", "application/json" } },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    if (response.error || response.status_code != 200 || response.text.empty())
    {
        WriteScannerLog("scan: http=" + std::to_string(response.status_code));
        return false;
    }

    const auto j = nlohmann::json::parse(response.text, nullptr, false);
    if (j.is_discarded())
    {
        WriteScannerLog("scan: invalid json");
        return false;
    }

    const int retcode = j.value("retcode", -1);
    WriteScannerLog("scan: app_id=" + std::to_string(static_cast<int>(gameType)) +
                    " retcode=" + std::to_string(retcode) +
                    " message=" + j.value("message", std::string{}));
    return retcode == 0;
}

inline bool ConfirmQRLogin(const std::string_view url, const std::string_view uid, const std::string_view gameToken, const std::string_view ticket, GameType gameType)
{
    const auto response = cpr::Post(
        cpr::Url{ url },
        cpr::Body{ nlohmann::json{
            { "app_id", static_cast<int>(gameType) },
            { "device", device_id },
            { "ticket", ticket },
            { "payload", { { "proto", "Account" }, { "raw", nlohmann::json{ { "uid", uid }, { "token", gameToken } }.dump() } } } }
                       .dump() },
        cpr::Header{ { "Content-Type", "application/json" } },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    if (response.error || response.status_code != 200 || response.text.empty())
    {
        WriteScannerLog("confirm: http=" + std::to_string(response.status_code));
        return false;
    }

    const auto j = nlohmann::json::parse(response.text, nullptr, false);
    if (j.is_discarded())
    {
        WriteScannerLog("confirm: invalid json");
        return false;
    }

    const int retcode = j.value("retcode", -1);
    WriteScannerLog("confirm: app_id=" + std::to_string(static_cast<int>(gameType)) +
                    " retcode=" + std::to_string(retcode) +
                    " message=" + j.value("message", std::string{}));
    return retcode == 0;
}

inline std::string makeSign(const nlohmann::json& data)
{
    std::string param;
    for (auto& [key, value] : data.items())
    {
        if (key == "sign")
            continue;
        const std::string strVal = value.is_string() ? value.get<std::string>() : value.dump();

        param += key + "=" + strVal + "&";
    }
    if (!param.empty())
        param.pop_back();
#ifdef _DEBUG
    std::cout << "make_param = " << param << std::endl;
#endif
    constexpr std::string_view key = "0ebc517adb1b62c6b408df153331f9aa";
    return HmacSha256(param, std::string(key));
}

inline std::string& getOAString()
{
    static std::mutex cacheMutex;
    static std::string cache;
    static bool cacheReady = false;
    // 失败标记：记录下一次允许重试的时刻。没有它的话「失败不缓存」会变成
    // 每次调用都重打一遍 —— scanConfirm 每扫一次就取一次这个串，断网时
    // 等于每扫一次白等满 4s。
    static long long retryAfterMs = 0;

    // 缓存可能在别的线程重试时被写入，直接返回 cache 的引用等于把一次并发赋值
    // 暴露给调用方；这里给每个线程一份快照，引用在本次调用内保持稳定。
    static thread_local std::string snapshot;

    bool needFetch = false;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        const long long nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count();
        needFetch = !cacheReady && nowMs >= retryAfterMs;
    }

    if (needFetch)
    {
        std::string fetched;
        try
        {
            // 连接 2.5s / 总 4s：这只是崩坏3 B 服可选的 dispatch 配置，
            // 不值得让登录或扫描线程陪着它一起等成「未响应」。
            const auto response = cpr::Get(
                cpr::Url{ "https://api.v6qbb.cloud/get_bh3_bilibili_oa" },
                cpr::ConnectTimeout{ 2500 },
                cpr::Timeout{ 4000 });
            if (response.error || response.status_code != 200 || response.text.empty())
            {
                APPLOG_WARN(std::string("getOAString: request failed, url="
                                        "https://api.v6qbb.cloud/get_bh3_bilibili_oa http=") +
                            std::to_string(response.status_code) +
                            " error=" + (response.error ? response.error.message : "none"));
            }
            else
            {
                fetched = response.text;
            }
        }
        catch (const std::exception& e)
        {
            APPLOG_ERROR(std::string("getOAString exception: ") + e.what());
        }
        catch (...)
        {
            APPLOG_ERROR("getOAString unknown exception");
        }

        // 只有成功才落缓存。原实现是函数内 static 初始化，一次断网就把空串钉死
        // 到进程退出，用户网络恢复后重新登录也永远拿不到 dispatch。
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (!fetched.empty())
        {
            cache = std::move(fetched);
            cacheReady = true;
        }
        else
        {
            // 失败也留痕，但只在 30s 内压住重试；超过就再试一次，
            // 这样网络恢复后不需要重启进程。
            retryAfterMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count() + 30000;
        }
    }

    // 网络请求全程在锁外（上面），锁内只做一次字符串拷贝，
    // 避免 UI 线程与扫描线程在这条路径上互相串行阻塞。
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        snapshot = cache;
    }
    return snapshot;
}

inline std::tuple<int, std::string, std::string, std::string> GetBH3ExternalLoginInfo(const std::string& uid, const std::string& access_key)
{
    const std::string bodyData = std::format(R"({{"access_key":"{}","uid":{}}})", access_key, uid);

    nlohmann::json body{
        { "device", "0000000000000000" },
        { "app_id", 1 },
        { "channel_id", 14 },
        { "data", bodyData }
    };
    body["sign"] = makeSign(body);
    const auto response = cpr::Post(
        cpr::Url{ api::mhy::bh3::v2_login },
        cpr::Header{ { "Content-Type", "application/json" } },
        cpr::Body{ body.dump() },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    const auto j = nlohmann::json::parse(response.text, nullptr, false);
    if (j.is_discarded() || !j.is_object())
    {
        APPLOG_WARN("GetBH3ExternalLoginInfo: unusable response, http=" +
                    std::to_string(response.status_code) +
                    " error=" + (response.error ? response.error.message : "none"));
        return { -1, {}, {}, {} };
    }

    const int retcode = j.value("retcode", -1);

#ifdef _DEBUG
    std::cout << "崩坏3验证结果 : " << response.text << std::endl;
#endif

    if (retcode != 0 || !j.contains("data") || !j["data"].is_object())
    {
        return { retcode, {}, {}, {} };
    }

    const auto& d = j["data"];
    return { 0,
             d.value("open_id", std::string{}),
             d.value("combo_token", std::string{}),
             d.value("combo_id", std::string{}) };
}

inline ScanRet scanCheck(const std::string& ticket)
{
    const std::string body = nlohmann::json{
        { "app_id", "1" },
        { "device", "0000000000000000" },
        { "ticket", ticket },
        { "ts", GetUnixTimeStampSeconds() }
    }.dump();

    const auto response = cpr::Post(
        cpr::Url{ api::mhy::bh3::qrcode_scan },
        cpr::Body{ body },
        cpr::Header{ { "Content-Type", "application/json" } },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    // 扫码线程每 1-2 秒轮一次，解析失败只算这一次失败，不能抛。
    const auto j = nlohmann::json::parse(response.text, nullptr, false);
    if (j.is_discarded() || !j.is_object())
    {
        APPLOG_WARN("scanCheck: unusable response, http=" +
                    std::to_string(response.status_code) +
                    " error=" + (response.error ? response.error.message : "none"));
        return ScanRet::FAILURE_1;
    }
    return j.value("retcode", -1) == 0 ? ScanRet::SUCCESS : ScanRet::FAILURE_1;
}

inline ScanRet scanConfirm(const std::string& ticket, const std::string& uid, const std::string& access_key, const std::string& name)
{
    auto [code, open_id, combo_token, combo_id] = GetBH3ExternalLoginInfo(uid, access_key);
    if (code != 0)
        return ScanRet::FAILURE_2;

    const auto raw =
        nlohmann::json{
            { "heartbeat", false },
            { "open_id", open_id },
            { "device_id", "0000000000000000" },
            { "app_id", "1" },
            { "channel_id", "14" },
            { "combo_token", combo_token },
            { "asterisk_name", name },
            { "combo_id", combo_id },
            { "account_type", "2" }
        };

    const auto ext =
        nlohmann::json{
            { "data", nlohmann::json{
                          { "accountType", "2" },
                          { "accountID", "" },
                          { "c", open_id },
                          { "accountToken", combo_token },
                          { "dispatch", getOAString() } } }
        };

    const nlohmann::json postBody{
        { "device", "0000000000000000" },
        { "app_id", 1 },
        { "ts", GetUnixTimeStampSeconds() },
        { "ticket", ticket },
        { "payload", nlohmann::json{
                         { "proto", "Combo" },
                         { "raw", raw.dump() },
                         { "ext", ext.dump() } } }
    };

#ifdef _DEBUG
    std::cout << postBody.dump() << std::endl;
#endif

    const auto response = cpr::Post(
        cpr::Url{ api::mhy::bh3::qrcode_confirm },
        cpr::Header{ { "Content-Type", "application/json" } },
        cpr::Body{ postBody.dump() },
        cpr::ConnectTimeout{ 3000 },
        cpr::Timeout{ 6000 });

    const auto j = nlohmann::json::parse(response.text, nullptr, false);
    if (j.is_discarded() || !j.is_object())
    {
        APPLOG_WARN("scanConfirm: unusable response, http=" +
                    std::to_string(response.status_code) +
                    " error=" + (response.error ? response.error.message : "none"));
        return ScanRet::FAILURE_2;
    }
    return j.value("retcode", -1) == 0 ? ScanRet::SUCCESS : ScanRet::FAILURE_2;
}
