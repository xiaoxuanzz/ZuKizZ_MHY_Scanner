#include "ConfigDate.h"

#include "AppLog.hpp"

#include <nlohmann/json.hpp>

#include <iostream>
#include <fstream>
#include <filesystem>

#ifdef __ANDROID__
#include <cstdlib>
#include <sys/stat.h>
#endif

ConfigDate::ConfigDate()
{
    m_config = loadConfig();
}

ConfigDate::~ConfigDate()
{
}

std::string ConfigDate::ConfigFilePath()
{
#ifdef _WIN32
    return AppLog::GetExeDir() + "\\Config\\userinfo.json";
#elif defined(__ANDROID__)
    // 原来这里是 "\\Config\\userinfo.json" 硬编码反斜杠。Windows 上没问题，
    // 安卓上直接致命：GetExeDir() 返回 "."，拼出来是
    //     .\Config\userinfo.json
    // 而 POSIX 里反斜杠只是普通文件名字符、不是分隔符，整串被当成一个文件名，
    // filesystem::path(...).parent_path() 于是返回空串，接着
    // createDefaultConfigFile 里的 create_directories("") 抛
    //     filesystem error: in create_directories: No such file or directory [""]
    // 这个异常一路冒到 main 的 catch，Android 上看到的就是「点开图标闪一下就没了」，
    // 而且配置文件从来没被写成功过 —— 扫码添加的账号存不住，重启就没了。
    //
    // 安卓改用应用私有目录 /data/data/<pkg>/files/Config，不需要任何权限。
    // 目录从 AppLog::AndroidPrivateDir() 取（读 /proc/self/cmdline 拿包名），
    // 不用 getenv("HOME")：Android 应用进程不导出 HOME，取不到会退到
    // /data/local/tmp，而那里应用没有写权限（实测 Permission denied）。
    const std::string dir = AppLog::AndroidPrivateDir() + "/Config";
    (void)mkdir(dir.c_str(), 0770);
    return dir + "/userinfo.json";
#else
    return AppLog::GetExeDir() + "/Config/userinfo.json";
#endif
}

ConfigDate& ConfigDate::getInstance()
{
    static ConfigDate instance;
    return instance;
}

void ConfigDate::updateConfig(const std::string& config)
{
    m_config = config;
    std::ofstream outFile(ConfigFilePath());
    outFile << nlohmann::json::parse(config).dump(4);
    outFile.close();
}

std::string ConfigDate::getConfig() const
{
    return m_config;
}

std::string ConfigDate::loadConfig()
{
    if (std::filesystem::exists(ConfigFilePath()))
    {
        const std::string& configContent = readConfigFile(ConfigFilePath());
        return configContent;
    }
    else
    {
        return defaultConfig();
    }
}

std::string ConfigDate::readConfigFile(const std::string& filePath)
{
    std::ifstream file(filePath);
    if (file.is_open())
    {
        const std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        file.close();
        std::cout << "读取配置文件成功。\n";
        return content;
    }
    else
    {
        std::cout << "无法读取配置文件。\n";
        return "";
    }
}

void ConfigDate::createDefaultConfigFile(const std::string& filePath, const std::string& Config)
{
    const std::filesystem::path directory = std::filesystem::path(filePath).parent_path();
    // 空 parent_path 说明 filePath 里没有任何分隔符（历史上安卓就用
    // ".\Config\userinfo.json" 撞过这个坑）。create_directories("") 会抛
    // filesystem_error，把整个进程带下去，所以先挡掉。
    if (!directory.empty() && !std::filesystem::exists(directory))
    {
        std::error_code ec;
        std::filesystem::create_directories(directory, ec);
        if (ec)
        {
            APPLOG_ERROR("create config dir failed: " + ec.message() + " path=" + directory.string());
            std::cout << "无法创建配置文件夹。\n";
            // 不再 exit(0)：以前这里静默退出，用户看到的是「双击没反应」，
            // 日志里一个字都没有。继续往下走，让后面的写失败自己报错。
        }
    }
    std::ofstream file(filePath);
    if (file.is_open())
    {
        file << Config;
        file.close();
        APPLOG_INFO("config file created: " + filePath);
        std::cout << "创建并写入默认配置文件成功。\n";
    }
    else
    {
        APPLOG_ERROR("cannot open config file for write: " + filePath);
        std::cout << "无法创建配置文件。\n";
    }
}

std::string ConfigDate::defaultConfig()
{
    const static char* defaultConfig = R"({"auto_exit": false,"auto_login":false,"auto_start": false,"account":[],"last_account":0,"live_room_id":"","live_room_ids":[],"num":0})";
    m_config = defaultConfig;
    createDefaultConfigFile(ConfigFilePath(), defaultConfig);
    return defaultConfig;
}
