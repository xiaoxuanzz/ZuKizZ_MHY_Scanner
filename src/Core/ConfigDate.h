#pragma once

#include <string>

class ConfigDate final
{
public:
    static ConfigDate& getInstance();
    void updateConfig(const std::string& config);
    std::string getConfig() const;
    std::string defaultConfig();

private:
    ConfigDate();
    ~ConfigDate();
    std::string m_config;
    ConfigDate(const ConfigDate& config) = delete;
    const ConfigDate& operator=(const ConfigDate& config) = delete;
    std::string loadConfig();
    std::string readConfigFile(const std::string& filePath);
    void createDefaultConfigFile(const std::string& filePath, const std::string& Config);
    /**
     * 配置文件路径。
     *
     * 原来是 "./Config/userinfo.json"，依赖进程工作目录恰好等于 exe 目录。
     * 从快捷方式（可能带 Start in）、计划任务、或在别处 cd 后启动时，
     * 这个相对路径会指向错误位置，create_directories 甚至会因无权限 exit(0)。
     * 这里改成每次基于 exe 目录解析，彻底与 cwd 解耦。
     */
    static std::string ConfigFilePath();
};