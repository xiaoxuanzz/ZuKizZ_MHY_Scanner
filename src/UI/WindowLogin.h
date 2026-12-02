#pragma once

#include <array>
#include <iostream>
#include <atomic>

#include <opencv2/opencv.hpp>
#include <QTabwidget>
#include <QWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QBoxLayout>
#include <QLabel>
#include <QThread>
#include <QThreadPool>
#include <QMessagebox>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QCheckBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QImage>
#include <QMutex>
#include <QPointer>

#include "WindowGeeTest.h"
#include "ApiDefs.hpp"

class WindowLogin : public QWidget
{
    Q_OBJECT
public:
    WindowLogin(QWidget* parent = nullptr);
    ~WindowLogin();
    Q_DISABLE_COPY(WindowLogin)

signals:
    void showMessagebox(const QString& Message);
    void showWindowGeeTest(const bool show);
    void AddUserInfo(const std::string& name, const std::string token, const std::string uid, const std::string mid, const std::string type);
    void QrcodeLoginResult(bool result);
    void StartQRCodeTimer();
    // 二维码相关的 UI 更新一律走信号回到 GUI 线程，禁止在工作线程直接碰 QWidget
    void QrcodeText(const QString& text);
    void QrcodeImage(const QImage& image);
    void ButtonEnabled(bool enabled);

private slots:

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    WindowGeeTest m_WindowGeeTest{ this };
    std::array<QWidget*, 3> tabs{};
    static constexpr std::array<const std::string_view, 3> tabsName{ "Cookie登录", "扫码登录", "Bilibili崩坏3登录" };
    QTabWidget* tabWidget{};
    QHBoxLayout* MainHLayout{};

    void InitTabs0();
    QVBoxLayout* Tab0MainVLayout{};
    QLabel* AreaCodeLabel{};
    QLineEdit* phoneNumberLineEdit{};
    QPushButton* pbtSend{};
    QHBoxLayout* Tab0HLayout0{};
    QLineEdit* verifyCodeLineEdit{};
    QHBoxLayout* Tab0HLayout1{};
    QPushButton* Tab0pbtConfirm{};
    QPushButton* Tab0pbtCancel{};
    QHBoxLayout* Tab0HLayout2{};
    QTimer* Tabs0Timer;
    int remainingSeconds{};

    void InitTabs1();
    QVBoxLayout* Tab1MainVLayout{};
    QPushButton* UpdateQrcodeButton{};
    QImage QRCodeQImage{ 305, 305, QImage::Format_Indexed8 };
    cv::Mat QrcodeMat{};
    inline static QThreadPool QrcodePool{};
    QLabel* QRCodelabel{};
    QLabel* Prompt{};
    QTimer* QrcodeTimer;
    std::string ticket;
    QMutex ticketMutex;   // ticket 由两个线程池共享，读写必须加锁
    std::atomic_bool AllowDrawQRCode{};

    void InitTabs2();
    QVBoxLayout* Tab2MainVLayout{};
    QLineEdit* lineEditCookie{};
    QPushButton* pBtofficialLogin{};
    QPushButton* pBtofficialreject{};
    QHBoxLayout* Tab2ButtonHLayout{};

    void InitTabs3();
    QVBoxLayout* Tab3MainVLayout{};
    QVBoxLayout* Tab3VLayout0{};
    QLineEdit* lineEditAccount{};
    QLineEdit* lineEditPwd{};
    QVBoxLayout* Tab3VLayout1{};
    QCheckBox* checkBoxShowPw{};
    QHBoxLayout* Tab3HLayout2{};
    QPushButton* Tab3pBtConfirm{};
    QPushButton* Tab3pBtCancel{};

    void Initconnect();

    void ResultByLoginBH3BiLiBiLi(const auto& result);
    void ResultByLoginOfficial(const auto& result);
    void StartQRCodeLogin();
    void CheckQRCodeLoginState();

    GeetestData GeeTestInfo{};
};