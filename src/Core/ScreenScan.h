#pragma once

#ifdef _WIN32

#include <windows.h>

#include <opencv2/core.hpp>

class ScreenScan
{
public:
	ScreenScan();
	double static getZoom();
	cv::Mat getScreenshot();
	cv::Mat getScreenshot(int x, int y, int width, int height);

private:
	int m_width;
	int m_height;
	HDC m_screenDC;
	HDC m_compatibleDC;
	HBITMAP m_hBitmap;
	LPVOID m_screenshotData = nullptr;
};

#else

#include <opencv2/core.hpp>

class ScreenScan
{
public:
	ScreenScan() = default;
	double static getZoom() { return 1.0; }
	cv::Mat getScreenshot() { return {}; }
	cv::Mat getScreenshot(int, int, int, int) { return {}; }
};

#endif
