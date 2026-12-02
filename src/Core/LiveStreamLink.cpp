#include "LiveStreamLink.h"

#include <format>
#include <fstream>
#include <regex>
#include <random>
#include <chrono>
#include <cctype>
#include <utility>
#include <algorithm>
#include <vector>

#include <nlohmann/json.hpp>

#include "AppLog.hpp"
#include <cpr/cpr.h>

namespace
{
const std::string kBiliUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "Chrome/126.0.0.0 Safari/537.36";

std::string Trim(std::string value)
{
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
    {
        value.erase(value.begin());
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
    {
        value.pop_back();
    }
    return value;
}

std::string NormalizeBiliRoomID(std::string value)
{
    value = Trim(std::move(value));
    std::smatch match;
    const std::regex liveUrlPattern(R"(live\.bilibili\.com/(?:blanc/)?(\d+))", std::regex::icase);
    if (std::regex_search(value, match, liveUrlPattern) && match.size() > 1)
    {
        return match[1].str();
    }
    const std::regex queryPattern(R"((?:[?&](?:room_id|id)=)(\d+))", std::regex::icase);
    if (std::regex_search(value, match, queryPattern) && match.size() > 1)
    {
        return match[1].str();
    }
    return value;
}

cpr::Header BiliHeaders(const std::string& roomID)
{
    const std::string referer = roomID.empty()
        ? "https://live.bilibili.com/"
        : std::format("https://live.bilibili.com/{}", roomID);
    return cpr::Header{
        { "User-Agent", kBiliUserAgent },
        { "Referer", referer },
        { "Origin", "https://live.bilibili.com" },
        { "Accept", "application/json, text/plain, */*" },
    };
}

std::string BuildBiliStreamUrl(const nlohmann::json& codec)
{
    if (!codec.contains("base_url") || !codec.contains("url_info") || !codec["url_info"].is_array())
    {
        return "";
    }
    const std::string baseUrl = codec["base_url"].get<std::string>();
    for (const auto& urlInfo : codec["url_info"])
    {
        if (!urlInfo.contains("host") || !urlInfo.contains("extra"))
        {
            continue;
        }
        const std::string host = urlInfo["host"].get<std::string>();
        const std::string extra = urlInfo["extra"].get<std::string>();
        if (!host.empty() && !baseUrl.empty())
        {
            return host + baseUrl + extra;
        }
    }
    return "";
}
}

// ————————————————————— 输入归一化 —————————————————————
// 移植自 LiveStreamPlayer/src/LiveStreamLink.cpp：
// 用户可能粘贴整段分享文案、带追踪参数的链接、短链或纯数字，
// 这里统一抽出干净的房间号，避免把整条 URL 塞进 room_init 的 id 参数。

namespace
{
std::string ToLowerCopy(std::string v)
{
    std::transform(v.begin(), v.end(), v.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return v;
}

// 从分享文案里取第一个 http(s) 链接
std::string FirstUrlInText(const std::string& text)
{
    const std::regex urlRe(R"((https?://[^\s<>"']+))", std::regex::icase);
    std::smatch m;
    if (std::regex_search(text, m, urlRe))
    {
        std::string url = m[1].str();
        while (!url.empty() &&
               (url.back() == '.' || url.back() == ',' || url.back() == ')' ||
                url.back() == ';' || url.back() == ']' || url.back() == '"' ||
                url.back() == '\xef'))   // 中文标点被截断时留下的半个字节
        {
            url.pop_back();
        }
        return url;
    }
    return "";
}

bool HasHttpUrl(const std::string& v)
{
    const std::string lower = ToLowerCopy(v);
    return lower.find("http://") != std::string::npos
        || lower.find("https://") != std::string::npos;
}

bool AllDigits(const std::string& v)
{
    return !v.empty() &&
           std::all_of(v.begin(), v.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}
}

std::string ResolveShortLink(const std::string& input)
{
    std::string url = HasHttpUrl(input) ? FirstUrlInText(input) : Trim(input);
    if (url.empty())
    {
        url = Trim(input);
    }

    const std::regex shortRe(
        R"(https?://(?:v\.douyin\.com|b23\.tv|bili2233\.cn)/[A-Za-z0-9_\-]+)",
        std::regex::icase);
    if (!std::regex_search(url, shortRe))
    {
        return url;
    }
    try
    {
        const cpr::Header headers = { { "User-Agent", kBiliUserAgent } };
        auto r = cpr::Get(cpr::Url{ url }, headers, cpr::Timeout{ 12000 });
        if (!r.error && !r.url.str().empty())
        {
            return r.url.str();
        }
    }
    catch (const std::exception&)
    {
    }
    return url;
}

bool IsShortLinkInput(const std::string& input)
{
    const std::string lower = ToLowerCopy(input);
    return lower.find("v.douyin.com") != std::string::npos
        || lower.find("b23.tv") != std::string::npos
        || lower.find("bili2233.cn") != std::string::npos;
}

LivePlatform DetectPlatform(const std::string& input)
{
    const std::string lowered = ToLowerCopy(Trim(input));

    if (lowered.find("douyin.com") != std::string::npos
        || lowered.find("iesdouyin.com") != std::string::npos
        || lowered.find("amemv.com") != std::string::npos
        || input.find("\xe6\x8a\x96\xe9\x9f\xb3") != std::string::npos)   // 抖音
    {
        return LivePlatform::Douyin;
    }
    if (lowered.find("bilibili.com") != std::string::npos
        || lowered.find("b23.tv") != std::string::npos
        || lowered.find("bili2233.cn") != std::string::npos
        || input.find("\xe5\x93\x94\xe5\x93\xa9") != std::string::npos)   // 哔哩
    {
        return LivePlatform::BiliBili;
    }
    return LivePlatform::Douyin;
}

std::string ExtractRoomID(const std::string& input)
{
    std::string value = Trim(input);

    // 1) 短链先展开，房间号才会浮出来
    if (IsShortLinkInput(value))
    {
        value = ResolveShortLink(value);
    }

    // 2) 分享文案里带 URL → 只取 URL 部分参与后续匹配
    if (HasHttpUrl(value))
    {
        const std::string url = FirstUrlInText(value);
        if (!url.empty())
        {
            value = url;
        }
    }

    std::smatch match;

    // 3) B 站直播链接：live.bilibili.com/<id>、/blanc/<id>、/h5/<id>
    const std::regex biliLiveRe(R"(live\.bilibili\.com/(?:blanc/|h5/)?(\d+))", std::regex::icase);
    if (std::regex_search(value, match, biliLiveRe) && match.size() > 1)
    {
        return match[1].str();
    }

    // 4) 抖音直播链接：live.douyin.com/<id>
    const std::regex douyinLiveRe(R"(live\.douyin\.com/(\d+))", std::regex::icase);
    if (std::regex_search(value, match, douyinLiveRe) && match.size() > 1)
    {
        return match[1].str();
    }

    // 5) 抖音分享回跳：webcast.amemv.com/...?room_id=xxx
    const std::regex webcastRe(
        R"(webcast\.amemv\.com[^\s]*?[?&](?:room_id|web_rid)=(\d+))", std::regex::icase);
    if (std::regex_search(value, match, webcastRe) && match.size() > 1)
    {
        return match[1].str();
    }

    // 6) 任意 URL 的 query 参数
    const std::regex queryRe(R"([?&](?:room_id|roomid|web_rid|id)=(\d+))", std::regex::icase);
    if (std::regex_search(value, match, queryRe) && match.size() > 1)
    {
        return match[1].str();
    }

    // 7) 纯数字
    if (AllDigits(value))
    {
        return value;
    }

    // 8) 还带 URL 却抽不出房间号 → 返回空，交给上层提示，不要瞎猜数字
    if (HasHttpUrl(value)
        || value.find("douyin.com") != std::string::npos
        || value.find("bilibili.com") != std::string::npos
        || value.find("b23.tv") != std::string::npos
        || value.find("amemv.com") != std::string::npos)
    {
        return "";
    }

    // 9) 兜底：文本里夹着长数字（例如「直播间 21144080」）
    const std::regex numRe(R"((\d{3,}))");
    if (std::regex_search(value, match, numRe) && match.size() > 1)
    {
        return match[1].str();
    }

    // 10) 既不是数字也不是带房间号的链接 → 返回空，交给上层提示。
    //     避免把 "not a link" 这类文本原样送进取流接口。
    return "";
}

LiveBili::LiveBili(const std::string& roomID) :
    // ExtractRoomID 已覆盖 B 站的各种链接形态；若抽不出（返回空）再退回原有规则
    roomID([](const std::string& in) {
        std::string id = ExtractRoomID(in);
        return id.empty() ? NormalizeBiliRoomID(in) : id;
    }(roomID))
{
}

LiveStreamInfo LiveBili::GetLiveStreamInfo()
{
    // 获取房间初始化信息
    auto r = cpr::Get(
        cpr::Url{ std::format("{}?id={}", api::live::bili::room_init.c_str(), roomID) },
        BiliHeaders(roomID));
    if (r.error || r.status_code != 200 || r.text.empty())
    {
        APPLOG_ERROR("LiveBili room_init: http=" + std::to_string(r.status_code) +
                     " err=" + r.error.message + " bodyLen=" + std::to_string(r.text.size()));
        return { LiveStreamStatus::Error, "" };
    }
    try
    {
        auto roomInfo = nlohmann::json::parse(r.text, nullptr, false);
        if (roomInfo.is_discarded())
        {
            return { LiveStreamStatus::Error, "" };
        }
        int code = roomInfo["code"].get<int>();
        if (code == 60004)
        {
            APPLOG_ERROR("LiveBili room_init: code=60004 room not exist, roomID=" + roomID);
            return { LiveStreamStatus::Absent, "" };
        }
        if (code != 0)
        {
            APPLOG_ERROR("LiveBili room_init: code=" + std::to_string(code) +
                         " msg=" + roomInfo.value("message", std::string{}) +
                         " (可能被风控/需要 cookie)");
            return { LiveStreamStatus::Error, "" };
        }
        const auto& data = roomInfo["data"];
        int liveStatus = data["live_status"].get<int>();
        APPLOG_INFO("LiveBili room_init: live_status=" + std::to_string(liveStatus) +
                    " room_id=" + std::to_string(data.value("room_id", 0)) +
                    " uid=" + std::to_string(data.value("uid", 0)));
        if (liveStatus != 1)
        {
            APPLOG_WARN("LiveBili: live_status!=1 → NotLive（若浏览器能看到画面，"
                        "说明这里被风控/缓存误导，可考虑放宽此检查）");
            return { LiveStreamStatus::NotLive, "" };
        }
        // 更新真实房间ID
        if (data.contains("room_id"))
        {
            realRoomID = std::to_string(data["room_id"].get<long long>());
        }

        std::string link = GetLinkByRealRoomID(realRoomID);
        if (link.empty())
        {
            return { LiveStreamStatus::Error, "" };
        }
        return { LiveStreamStatus::Normal, link };
    }
    catch (const nlohmann::json::exception& e)
    {
        return { LiveStreamStatus::Error, "" };
    }
}

std::string LiveBili::GetLinkByRealRoomID(const std::string& realRoomID)
{
    const cpr::Parameters params = {
#if 0
        appkey:iVGUTjsxvpLeuDCf
        build:6215200
        c_locale:zh_CN
#endif
        { "codec", "0,1" },
#if 0
        device:web
        device_name:VTR-AL00
        dolby:1
#endif
        { "format", "0,1,2" },
#if 0
        free_type:0
        http:1
        mask:0
        mobi_app:web
        network:wifi
        no_playurl:0
#endif
        { "only_audio", "0" },
        { "only_video", "0" },
#if 0
        //TODO platform 会影响下载时使用的referer
        {"platform", "h5" },
        play_type:0
#endif
        { "platform", "web" },
        { "protocol", "0,1" },
        { "ptype", "8" },
        { "qn", "10000" },
        { "room_id", realRoomID },
#if 0
        s_locale:zh_CN
        statistics:{\"appId\":1,\"platform\":3,\"version\":\"6.21.5\",\"abtest\":\"\"}
#endif
    };
    return GetStreamUrl(params);
}

std::string LiveBili::GetStreamUrl(const cpr::Parameters param)
{
    auto r = cpr::Get(cpr::Url{ api::live::bili::v2_play_info }, param, BiliHeaders(realRoomID));
    if (r.error || r.status_code != 200 || r.text.empty())
    {
        return "";
    }
    try
    {
        auto playInfo = nlohmann::json::parse(r.text, nullptr, false);
        if (playInfo.is_discarded())
        {
            return "";
        }
        if (!playInfo.contains("code") || playInfo["code"].get<int>() != 0)
        {
            return "";
        }
        const auto& data = playInfo["data"];
        const auto& playurl_info = data["playurl_info"];
        APPLOG_INFO("LiveBili playurl: playurl_info=" +
                    std::string(playurl_info.is_null() ? "null" :
                                (playurl_info.is_object() ? "object" : "other")) +
                    " code=" + std::to_string(playInfo.value("code", -1)));
        const auto& playurl = playurl_info["playurl"];
        if (!playurl.contains("stream") || !playurl["stream"].is_array())
        {
            APPLOG_ERROR("LiveBili playurl: no stream array (playurl_info 为空多数是未开播/轮播)");
            return "";
        }

        std::string fallbackUrl;
        for (const auto& stream : playurl["stream"])
        {
            const bool preferredProtocol = stream.value("protocol_name", "") == "http_stream";
            if (!stream.contains("format") || !stream["format"].is_array())
            {
                continue;
            }
            for (const auto& format : stream["format"])
            {
                const bool preferredFormat = format.value("format_name", "") == "flv";
                if (!format.contains("codec") || !format["codec"].is_array())
                {
                    continue;
                }
                for (const auto& codec : format["codec"])
                {
                    const std::string streamUrl = BuildBiliStreamUrl(codec);
                    if (streamUrl.empty())
                    {
                        continue;
                    }
                    if (fallbackUrl.empty())
                    {
                        fallbackUrl = streamUrl;
                    }
                    if (preferredProtocol && preferredFormat && codec.value("codec_name", "") == "avc")
                    {
                        return streamUrl;
                    }
                }
            }
        }
        return fallbackUrl;
    }
    catch (const nlohmann::json::exception& e)
    {
        return "";
    }
}

LiveDouyin::LiveDouyin(const std::string& roomID) :
    // 抖音原来直接用原始输入，粘贴链接时整条 URL 会被拼进 web_rid 参数，
    // 服务端判定房间不存在。这里同样做归一化。
    m_roomID(ExtractRoomID(roomID))
{
}

LiveStreamInfo LiveDouyin::GetLiveStreamInfo()
{
    try
    {
        // 构建请求参数
        std::string user_agent =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
            "(KHTML, like Gecko) Chrome/92.0.4515.159 Safari/537.36";

        const cpr::Header headers = {
            { "User-Agent", user_agent },
            { "referer", "https://live.douyin.com/" },
            { "cookie", "enter_pc_once=1; UIFID_TEMP=29a1f63ec682dc0a0df227dd163e2b46e3a6390e403335fa4c2c6d1dc0ec5ffa7a288170e8828ecb8b2f0f16b3219daa18ad5d7faf7fb5fbb64df454c3b471cc1db9c0b5eb2cbc8e0cb1e690f5c1fbd6; stream_recommend_feed_params=%22%7B%5C%22cookie_enabled%5C%22%3Atrue%2C%5C%22screen_width%5C%22%3A2560%2C%5C%22screen_height%5C%22%3A1440%2C%5C%22browser_online%5C%22%3Atrue%2C%5C%22cpu_core_num%5C%22%3A16%2C%5C%22device_memory%5C%22%3A8%2C%5C%22downlink%5C%22%3A10%2C%5C%22effective_type%5C%22%3A%5C%224g%5C%22%2C%5C%22round_trip_time%5C%22%3A50%7D%22; hevc_supported=true; odin_tt=363047b47492a2e153d67e7022684ffd83726a0c57322991e6650da1dbe2fc0adb471e8be38efa85bf0ab9788a8e237d481c8fc488ef859f4476fc6ffd50dd31a258add2954b3fcf03cd546357df6a53; strategyABtestKey=%221772897157.15%22; passport_csrf_token=d71952d93315e4df5cc8373e4cdc2447; passport_csrf_token_default=d71952d93315e4df5cc8373e4cdc2447; home_can_add_dy_2_desktop=%221%22; biz_trace_id=fab9d888; ttwid=1%7CP0feYUzzIsbXr2aaLLBWHYtwVD4-6CV2voO9bAUQ7PU%7C1772897161%7Cd72bed8f6f576a1dfb7b8d1032c76706ce93b3ba3ac5b21e79501db1c2f17c9f; __security_mc_1_s_sdk_crypt_sdk=0ef27763-40a0-b3c3; bd_ticket_guard_client_data=eyJiZC10aWNrZXQtZ3VhcmQtdmVyc2lvbiI6MiwiYmQtdGlja2V0LWd1YXJkLWl0ZXJhdGlvbi12ZXJzaW9uIjoxLCJiZC10aWNrZXQtZ3VhcmQtcmVlLXB1YmxpYy1rZXkiOiJCSjhja053TW16SWxIVWQzazF4d2F6bXdQdm1JZjUrcElEVWR2MmpTN3czVWRKRWZ6djBIN1g5Z3dINUNnRkpSSGIzOEFvWTZYSEZsOEdWcGd1dmN4OGc9IiwiYmQtdGlja2V0LWd1YXJkLXdlYi12ZXJzaW9uIjoyfQ%3D%3D; bd_ticket_guard_client_web_domain=2; bd_ticket_guard_client_data_v2=eyJyZWVfcHVibGljX2tleSI6IkJKOGNrTndNbXpJbEhVZDNrMXh3YXptd1B2bUlmNStwSURVZHYyalM3dzNVZEpFZnp2MEg3WDlnd0g1Q2dGSlJIYjM4QW9ZNlhIRmw4R1ZwZ3V2Y3g4Zz0iLCJyZXFfY29udGVudCI6InNlY190cyIsInJlcV9zaWduIjoiNkxSc0hxbFZ4bUhHSFVzMCtsQ0dLaGNlU242bVZxZzRRRFJmdjJ1RzZCaz0iLCJzZWNfdHMiOiIjaUZua3E0M0pNV25FWGlQNW15b3grVTlWdUNrL3B4ZnQveVlsL3o5eWdpWnRSOUZjbEZSSmFGOXk1T1lWIn0%3D; sdk_source_info=7e276470716a68645a606960273f276364697660272927676c715a6d6069756077273f276364697660272927666d776a68605a607d71606b766c6a6b5a7666776c7571273f275e58272927666a6b766a69605a696c6061273f27636469766027292762696a6764695a7364776c6467696076273f275e582729277672715a646971273f2763646976602729277f6b5a666475273f2763646976602729276d6a6e5a6b6a716c273f2763646976602729276c6b6f5a7f6367273f27636469766027292771273f27343636343334323c3d37323234272927676c715a75776a716a666a69273f2763646976602778; bit_env=7NCrRegY020LGVG5Yx8HFRWB73RARpFbj-iyQ1LwqU0cDI9moZj9ecPpsbpkSaMTEyZqsilIKiI_lt70BB_G6Dod7wN8rkLhE631Bz9wC_ixgEAlNeIdElXvK3C9gool9MEa3Y5xuHt4r36Y7HkF5YAELvmsxcB8412Lfy3XuXNgybsvbLqhJrUhs-rG5nU1V-xyc70ffKH2TqV_ZxyfiI1Qn7a3LENvJkf8V9ntSbLM3qoKcG5so8A6lMQ5LoyEsZgIq4i-rMHEO1Bc13y9wvk3oi-sJI76Ez-qeR_ArnBjdI6ZLTG_MUWfLeu9Ikz79n1nYgUl8r6sEXw3L3au4iOY5cfKhxFNEOszmGtoiAE8n91LvALTHWW_yZgi93E_ne4h-gOaqKLccAN05tCphxDc1uAoS3i4jBcKdnyF6ZVyGuJ_FSi4NQFvVGupfejzLbrfZoWDfGj6pgZpGEMCHnF0w_ajPy3jko_TKwdpi7DW6q49w-fjUYSjc3vJ137yj0N3um5dVKvIFJM1v0yBsavXNheto_S1GKCVq-6LTcM%3D; gulu_source_res=eyJwX2luIjoiOWYxNmJiYTEwNTIwMTgyMzIwOGMyZWYyYzllN2RkYWE1YjRjNTgzYmI0ZDhkYzAwNWNlODQxZjgwNTU3MzA5ZCJ9; passport_auth_mix_state=nt3zeeuup2eyy8cn750jdgpj52a9ldxlw3vzw45ba2eu8j77; is_dash_user=1; x-web-secsdk-uid=17063330-58d4-4719-9971-dba52fc661ab; __live_version__=%221.1.4.9549%22; has_avx2=null; device_web_cpu_core=16; device_web_memory_size=8; webcast_local_quality=null; live_use_vvc=%22false%22; csrf_session_id=5fe8f9d1180e55817920dae0808993ba; live_debug_info=%7B%22roomId%22%3A%227614515520083118863%22%2C%22resolution%22%3A%7B%22width%22%3A1920%2C%22height%22%3A1080%7D%2C%22fps%22%3A70%2C%22audioDataRate%22%3A48000%2C%22droppedFrames%22%3A4%2C%22totalFrames%22%3A65%2C%22videoBuffer%22%3A%5B%5D%2C%22src%22%3A%22https%3A%2F%2Fpull-flv-q13.douyincdn.com%2Fthirdgame%2Fstream-695437557938520894.flv%3Farch_hrchy%3Dh1%26exp_hrchy%3Dh1%26expire%3D1773502023%26major_anchor_level%3Dcommon%26sign%3D5d4807ba64265f674729e812ec33618c%26t_id%3D037-202603072327037BDC1553A514D5F37F8C-QZsvPZ%26unique_id%3Dstream-695437557938520894_830_flv%26_session_id%3D037-202603072327037BDC1553A514D5F37F8C-QZsvPZ.1772897224232.33396%26rsi%3D1%26abr_pts%3D-800%22%2C%22linkmicInfo%22%3A%7B%22uiLayout%22%3A0%2C%22playModes%22%3A%5B%5D%2C%22allDevices%22%3A%22%E8%BF%9E%E7%BA%BF%E8%AE%BE%E5%A4%87%EF%BC%9A%E7%94%B3%E8%AF%B7%E8%BF%9E%E7%BA%BF%E5%90%8E%E6%89%8D%E8%8E%B7%E5%8F%96%22%2C%22audioInputs%22%3A%5B%5D%2C%22videoInputs%22%3A%5B%5D%7D%2C%22href%22%3A%22https%3A%2F%2Flive.douyin.com%2F262229562462%3Fanchor_id%3D60708713854%26follow_status%3D0%26is_vs%3D0%26vs_ep_group_id%3D%26vs_episode_id%3D%26vs_episode_stage%3D%26vs_season_id%3D%22%7D; fpk1=U2FsdGVkX19Xphctu6x8/IFxEj3mGvQobR7U2Gy90RThMds9G7h1ZgbvhsMLPFfJL+8+eZ5CzEghbCVjENUCnA==; fpk2=800cce95768a9a4605cb3f6b181e9057; h265ErrorNum=-1; webcast_leading_last_show_time=1772897235315; webcast_leading_total_show_times=1; IsDouyinActive=false; live_can_add_dy_2_desktop=%220%22" }
        };
        std::string params =
            "aid=6383&app_name=douyin_web&live_id=1&device_platform=web&"
            "browser_language=zh-CN&browser_platform=Win32&browser_name=Edge&"
            "browser_version=139.0.0.0&is_need_double_stream=false&web_rid=" +
            m_roomID;
        const std::string url = std::string(api::live::douyin::room) + params;
        auto response = cpr::Get(cpr::Url{ url }, headers);
        if (response.error || response.status_code != 200 || response.text.empty())
        {
            return { LiveStreamStatus::Error, "" };
        }
        auto streamInfo = nlohmann::json::parse(response.text);
        int status_code = streamInfo["status_code"].get<int>();
        if (status_code != 0)
        {
            return { LiveStreamStatus::Absent, "" };
        }
        // 获取直播数据
        const auto& data = streamInfo["data"]["data"][0];
        int status = data["status"].get<int>();
        // 抖音 status == 2 代表是开播的状态
        if (status == 2)
        {
            std::string link = GetStreamLinkFromResponse(data);
            if (link.empty())
            {
                return { LiveStreamStatus::Error, "" };
            }
            return { LiveStreamStatus::Normal, link };
        }
        // status == 4 代表未开播
        else if (status == 4)
        {
            return { LiveStreamStatus::NotLive, "" };
        }
        return { LiveStreamStatus::Error, "" };
    }
    catch (...)
    {
        return { LiveStreamStatus::Error, "" };
    }
}

std::string LiveDouyin::GetStreamLinkFromResponse(const nlohmann::json& data)
{
    try
    {
        const auto& stream_url = data["stream_url"];

        if (stream_url.contains("pull_datas"))
        {
            const auto& pullDatas = stream_url["pull_datas"];
            if (!pullDatas.empty())
            {
                auto doubleScreenStreams = pullDatas.begin().value();
                std::string stream_data_str = doubleScreenStreams["stream_data"].get<std::string>();
                auto streamData = nlohmann::json::parse(stream_data_str);

                return streamData["data"]["origin"]["main"]["flv"].get<std::string>();
            }
        }
        if (stream_url.contains("live_core_sdk_data"))
        {
            std::string stream_data_str =
                stream_url["live_core_sdk_data"]["pull_data"]["stream_data"].get<std::string>();
            auto streamData = nlohmann::json::parse(stream_data_str);

            return streamData["data"]["origin"]["main"]["flv"].get<std::string>();
        }

        return "";
    }
    catch (...)
    {
        return "";
    }
}

LiveStreamInfo GetLiveInfo(const LivePlatform platform, const std::string& roomID)
{
    switch (platform)
    {
    case LivePlatform::Douyin:
        return GetLiveInfo<LiveDouyin>(roomID);
    case LivePlatform::BiliBili:
        return GetLiveInfo<LiveBili>(roomID);
    default:
        return LiveStreamInfo{ LiveStreamStatus::Error };
    }
}
