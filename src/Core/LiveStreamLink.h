#pragma once

#include <string>
#include <nlohmann/json.hpp>
#include <memory>

#include "ApiDefs.hpp"

namespace cpr
{
class Parameters;
};

enum class LiveStreamStatus : uint8_t
{
    Normal = 0,
    Absent = 1,
    NotLive = 2,
    Error = 3
};

enum class LivePlatform
{
    Douyin = 0,
    BiliBili = 1
};

struct LiveStreamInfo
{
    LiveStreamStatus status;
    std::string link;
};

class LiveBili
{
public:
    explicit LiveBili(const std::string& roomID);
    LiveStreamInfo GetLiveStreamInfo();

private:
    std::string GetLinkByRealRoomID(const std::string& realRoomID);
    std::string GetStreamUrl(const cpr::Parameters param);

    std::string roomID;
    std::string realRoomID;
};

class LiveDouyin
{
public:
    explicit LiveDouyin(const std::string& roomID);
    LiveStreamInfo GetLiveStreamInfo();

private:
    std::string GetStreamLinkFromResponse(const nlohmann::json& data);
    std::string m_roomID;
};

template<typename T>
LiveStreamInfo GetLiveInfo(const std::string& roomID)
{
    return T(roomID).GetLiveStreamInfo();
}

LiveStreamInfo GetLiveInfo(const LivePlatform platform, const std::string& roomID);

// 把任意用户输入（分享文案 / 短链 / 带追踪参数的完整 URL / 纯数字房间号）
// 归一化成干净的房间号。
// 移植自 LiveStreamPlayer/src/LiveStreamLink.cpp，行为保持一致。
std::string ExtractRoomID(const std::string& input);

// 按输入里出现的域名/关键词判断平台；无法判断时返回 Douyin（沿用调用方默认）
LivePlatform DetectPlatform(const std::string& input);

// 输入里是否含需要联网展开的短链（b23.tv / v.douyin.com 等）
bool IsShortLinkInput(const std::string& input);

// 跟随重定向展开短链；非短链原样返回
std::string ResolveShortLink(const std::string& input);