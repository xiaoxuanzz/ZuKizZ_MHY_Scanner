#pragma once

#include <string>

#include <opencv2/opencv.hpp>

#ifdef _WIN32
#include <opencv2/wechat_qrcode.hpp>
#endif

class QRScanner
{
public:
	QRScanner();
	~QRScanner();
	void decodeSingle(const cv::Mat& img, std::string& qrCode);
	void decodeMultiple(const cv::Mat& img, std::string& qrCode);
private:
#ifdef _WIN32
	cv::Ptr<cv::wechat_qrcode::WeChatQRCode> detector;
#endif
	cv::QRCodeDetector simpleDetector;
};
