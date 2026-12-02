#pragma once

#include <vector>

#include <QRunnable>
#include <QMainWindow>
#include <QStackedWidget>
#include <QPushButton>
#include <QLabel>
#include <QTableWidget>
#include <QComboBox>
#include "CheckItem.hpp"
#include <QLineEdit>
#include <QTextEdit>

#include "ApiDefs.hpp"
#include "ConfigDate.h"
#include "LiveStreamLink.h"
#include "QRCodeForScreen.h"
#include "QRCodeForStream.h"
#include "WindowLogin.h"
#include "WindowAbout.h"

class OnlineUpdate :
    public QThread
{
public:
    OnlineUpdate() = default;
    void run();
    ~OnlineUpdate();
};

class configInitLoad :
    public QThread
{
    Q_OBJECT
public:
    configInitLoad() = default;
    void run();
    ~configInitLoad();
signals:
    void userinfoTrue();

private:
    ConfigDate* m_config = &ConfigDate::getInstance();
};

class WindowMain :
    public QMainWindow
{
    Q_OBJECT

public:
    WindowMain(QWidget* parent = nullptr);
    ~WindowMain();
    void insertTableItems(QString uid, QString userName, QString type, QString notes);
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* obj, QEvent* ev) override;
public Q_SLOTS:
    void AddAccount();
    void SetDefaultAccount();
    void DeleteAccount();

    void onStartScreen(bool clicked);
    void onStartStream(bool clicked);
    void pBtStop();

    void onAutoScreen();
    void onAutoExit();
    void onAutoLogin();

    void islogin(const ScanRet ret);
    void loginConfirmTip(const GameType gameType, bool b);
    void getInfo(int x, int y);
    void configInitUpdate();
    void updateNote(QTableWidgetItem* item);

Q_SIGNALS:
    void StopScanner();
    void AccountError();
    void LiveStreamLinkError(LiveStreamStatus status);
    void AccountNotSelected();
    void StartScanScreen();
    void StartScanLive();

private:
    void failure();
    void setupUI();
    void connectSignals();

    int countA = -1;
    ConfigDate* m_config = &ConfigDate::getInstance();
    nlohmann::json userinfo;
    QRCodeForScreen t1;
    QRCodeForStream t2;
    void liveIdError(const LiveStreamStatus status);
    int getSelectedRowIndex();
    bool checkDuplicates(const std::string uid);
    /// 按 uid 找账号在 userinfo["account"] 里的下标，找不到返回 -1。
    /// 判重与覆盖更新都走它，避免「判重说已存在，却又不知道是哪一行」。
    int findAccountRow(const std::string& uid) const;
    bool GetStreamLink(LivePlatform platform, const std::string& roomid, std::string& url, std::map<std::string, std::string>& heards);
    OnlineUpdate o;
    configInitLoad configinitload;
    void SetWindowToFront() const;
    WindowLogin* windowLogin{};
    void copyEntireRow(int row);
    void onTableRightClicked(const QPoint& pos);
    void refreshLiveRoomIds();
    /// 保存直播间输入。platformIndex >= 0 时一并记录平台，
    /// 让「纯数字房间号」下次能自证是抖音还是 B 站。
    void saveLiveRoomId(const QString& roomId, int platformIndex = -1);
    /// 按输入框文本把平台下拉框同步到历史记录的平台
    void applySavedPlatform(const QString& text);
    void startAccountSelfCheck();
    /// 只校验某一行账号，并把结果写回该行状态列。
    /// 添加/更新账号成功后立刻调用它，否则状态列要等到下次启动才刷新。
    void checkAccountRow(int row, const std::string& type, const std::string& token,
                         const std::string& uid, const std::string& mid);
    /// 写某一行的状态列。valid=true 绿、unknown=true 橙（网络没通，无从判断）、
    /// 其余红。分三档是为了别把「连不上服务器」画成「账号失效」—— 那会让用户
    /// 以为 token 废了去反复重扫，而实际上什么都没坏。
    void setAccountCheckStatus(int row, bool valid, const QString& status, bool unknown = false);
    /// 往主页「运行状态」框追加一行（自动加时间戳并滚到底部）。
    /// 从任意线程调用都安全：内部转成排队连接回 GUI 线程。
    void appendStatus(const QString& text);

    QStackedWidget* stackedWidget{};
    QTableWidget* tableWidget{};
    QComboBox* lineEditLiveId{};
    QComboBox* comboBoxPlatform{};
    QLineEdit* lineEditUname{};
    CheckItem* checkBoxAutoLogin{};
    CheckItem* checkBoxAutoScreen{};
    CheckItem* checkBoxAutoExit{};
    QPushButton* btnStartScreen{};
    QPushButton* btnStartStream{};
    QPushButton* btnHome{};
    QLabel* labelVersion{};
    QLabel* emptyHint{};
    QTextEdit* statusLog{};
};
