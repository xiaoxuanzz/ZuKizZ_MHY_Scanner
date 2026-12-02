#include "QRScanner.h"

#include <iostream>
#include <chrono>
#include <exception>

#include "AppLog.hpp"

#ifdef _WIN32
#endif

QRScanner::QRScanner()
{
#ifdef _WIN32
    // 基于 exe 目录解析成绝对路径。
    // 原来用 "./ScanModel/..." 依赖进程工作目录恰好是 exe 目录，
    // 从快捷方式/计划任务/其他 cwd 启动时会直接抛 assertion。
    const std::string dir = AppLog::GetExeDir() + "\\ScanModel\\";
    // 4 model files are read here; a missing/corrupt file makes WeChatQRCode
    // throw cv::Exception. This ctor runs inside a QThreadPool task
    // (thread_local QRScanner), so an escaping exception is std::terminate --
    // the UI just freezes and the process vanishes. Catch and fall back to
    // cv::QRCodeDetector: lower hit rate, but the process survives.
    try
    {
        detector = cv::makePtr<cv::wechat_qrcode::WeChatQRCode>(dir + "detect.prototxt",
                                                                dir + "detect.caffemodel",
                                                                dir + "sr.prototxt",
                                                                dir + "sr.caffemodel");
        detector->setScaleFactor(0.4);
    }
    catch (const std::exception& e)
    {
        detector.reset();
        APPLOG_ERROR(std::string("QRScanner: WeChatQRCode init failed, fallback to QRCodeDetector: ")
                     + e.what() + " (dir=" + dir + ")");
    }
    catch (...)
    {
        detector.reset();
        APPLOG_ERROR("QRScanner: WeChatQRCode init failed (unknown), fallback to QRCodeDetector");
    }
#endif
}

QRScanner::~QRScanner()
{
}

// ---------------------------------------------------------------------------
// 识别入口的异常边界
//
// 这两个函数都在 QThreadPool 的任务里跑。任务函数上没有 catch，
// 一旦 cv::Exception 逃出去，std::terminate 会直接结束进程，
// Windows 上表现为 0xC0000409（FAST_FAIL），栈里只剩
// WeChatQRCode / zxing Ref<> 的析构链 —— 现场看着像内存破坏，
// 实际只是一次没被接住的抛出。构造函数早就有边界了（见上），
// 这里把同样的边界补到两个 decode 上：识别失败 = 这帧没扫到，
// 清掉输出、记一行日志，让线程活着跑下一帧。
// ---------------------------------------------------------------------------
void QRScanner::decodeSingle(const cv::Mat& img, std::string& qrCode)
{
    try
    {
#ifndef TESTSPEED
        auto startTime = std::chrono::high_resolution_clock::now();
#endif
#ifdef _WIN32
        if (detector)
        {
            const std::vector<std::string>& strDecoded = detector->detectAndDecode(img);
            if (strDecoded.size() > 0)
            {
                qrCode = strDecoded[0];
            }
        }
        else
        {
            cv::Mat points;
            const std::string decoded = simpleDetector.detectAndDecode(img, points);
            if (!decoded.empty())
            {
                qrCode = decoded;
            }
        }
#else
        cv::Mat points;
        std::string decoded = simpleDetector.detectAndDecode(img, points);
        if (!decoded.empty())
        {
            qrCode = decoded;
        }
#endif
#ifndef TESTSPEED
        auto endTime = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::microseconds>(endTime - startTime).count();
        std::cout << static_cast<float>(duration) / 1000000 << " decode: " << qrCode << std::endl;
#endif
    }
    catch (const cv::Exception& e)
    {
        // 模型/输入导致的 OpenCV 异常：这帧作废，不要把半成品结果交给调用方。
        qrCode.clear();
        APPLOG_ERROR(std::string("QRScanner::decodeSingle cv::Exception: ") + e.what());
    }
    catch (const std::exception& e)
    {
        qrCode.clear();
        APPLOG_ERROR(std::string("QRScanner::decodeSingle: ") + e.what());
    }
    catch (...)
    {
        qrCode.clear();
        APPLOG_ERROR("QRScanner::decodeSingle unknown exception");
    }
}

void QRScanner::decodeMultiple(const cv::Mat& img, std::string& qrCode)
{
#ifdef _WIN32
    if (!detector)
    {
        // 退回到单码路径。decodeSingle 自己已经有异常边界，
        // 这里不再包一层，否则同一个异常会被记两遍日志。
        decodeSingle(img, qrCode);
        return;
    }
    try
    {
        const std::vector<std::string>& strDecoded = detector->detectAndDecode(img);
        // 先清空：没识别到时不能保留调用方的旧值，
        // 否则上一帧的票会被当成这一帧的结果重新触发一次确认。
        qrCode.clear();
        // 「识别到一个就够」：原来的循环没有 break，留下的其实是最后一个
        // 元素，与设计意图相反。改成取第一个即退出。
        if (!strDecoded.empty())
        {
            qrCode = strDecoded.front();
#ifdef _DEBUG
            std::cout << "decode:" << qrCode << std::endl;
#endif
        }
    }
    catch (const cv::Exception& e)
    {
        qrCode.clear();
        APPLOG_ERROR(std::string("QRScanner::decodeMultiple cv::Exception: ") + e.what());
    }
    catch (const std::exception& e)
    {
        qrCode.clear();
        APPLOG_ERROR(std::string("QRScanner::decodeMultiple: ") + e.what());
    }
    catch (...)
    {
        qrCode.clear();
        APPLOG_ERROR("QRScanner::decodeMultiple unknown exception");
    }
#else
    // 非 Windows 直接走单码路径，异常边界由 decodeSingle 负责。
    decodeSingle(img, qrCode);
#endif
}
