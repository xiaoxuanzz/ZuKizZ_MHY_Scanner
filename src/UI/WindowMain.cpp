#include "WindowMain.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <filesystem>
#include <limits>
#include <memory>
#include <stdexcept>
#include <tuple>

#include <QMessageBox>
// QMessageBox 头里只前置声明了 QAbstractButton，而 loginConfirmTip 要连
// &QAbstractButton::clicked（需要完整类型），所以显式包含。
#include <QAbstractButton>
#include <QWindow>
#include <QStringList>
#include <QClipboard>
#include <QColor>
#include <QLineEdit>
#include <QMetaObject>
#include <QPointer>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QFrame>
#include <QHeaderView>
#include <QMenu>
#include <QAction>
#include <QApplication>
#include <QDesktopServices>
#include <QUrl>
#include <QGraphicsDropShadowEffect>
#include <QTextEdit>
#include <QTextCursor>
#include <QScrollBar>
#include <QTime>
#include <QTimer>
#include <QThread>

#include "MhyApi.hpp"
#include "BSGameSDK.hpp"
#include "AppLog.hpp"
#include "Theme.hpp"

namespace
{
// —— 安全取配置字段 ——
// 以前满屏都是 QString::fromStdString(userinfo["account"][i]["uid"])、
// (int)userinfo["num"] 这种裸取：nlohmann 的 get<T>() 遇到 null 会抛
// type_error.302，异常一从 Qt 槽函数里逃出去就是「Windows 错误框 + 进程退出」。
// 用户的 userinfo.json 只要有一个字段是 null（手改过、旧版本写过、字段缺失），
// 任何一处裸取都能再崩一次，所以读配置统一走这几个函数：类型不符退回默认值，不抛。
QString JsonStr(const nlohmann::json& j, const char* key, const char* def = "")
{
    if (!j.is_object()) return QString::fromUtf8(def);
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return QString::fromUtf8(def);
    return QString::fromStdString(it->get<std::string>());
}

int JsonInt(const nlohmann::json& j, const char* key, int def = 0)
{
    if (!j.is_object()) return def;
    const auto it = j.find(key);
    if (it == j.end()) return def;
    if (it->is_number_integer()) return it->get<int>();
    // 配置里 num / last_account 可能是浮点（手改时写成 2.0），截断取整比退回默认值更贴近用户本意。
    if (it->is_number_float()) return static_cast<int>(it->get<double>());
    // auto_start / auto_exit 这类开关在 JSON 里是真的 true/false，不按 0/1 接住会被当成「没配置」。
    if (it->is_boolean()) return it->get<bool>() ? 1 : 0;
    // 也有把数字写成字符串的历史配置（"3"），能转就转，转不动才用默认值。
    if (it->is_string())
    {
        bool ok = false;
        const int v = QString::fromStdString(it->get<std::string>()).toInt(&ok);
        if (ok) return v;
    }
    return def;
}

// 账号数组的「安全长度」：num 可能为 null、也可能比 account 实际长度大
// （删号/手改之后就会出现）。所有遍历账号的地方都用它，别再用 num 直接当上界。
int JsonAccountCount(const nlohmann::json& j)
{
    if (!j.is_object()) return 0;
    const auto it = j.find("account");
    if (it == j.end() || !it->is_array()) return 0;
    const int size = static_cast<int>(it->size());
    const int num = JsonInt(j, "num", size);
    return std::max(0, std::min(num, size));
}

// 按下标取账号对象。countA 可以是 -1（未选中），配置也可能比界面短，
// 所以这里必须兜底：越界就返回一个空对象，让调用方的 JsonStr 拿到默认值，
// 而不是让 userinfo["account"][-1] 去撞 nlohmann 的越界断言。
const nlohmann::json& JsonAccountAt(const nlohmann::json& j, int index)
{
    static const nlohmann::json kEmpty = nlohmann::json::object();
    if (!j.is_object()) return kEmpty;
    const auto it = j.find("account");
    if (it == j.end() || !it->is_array()) return kEmpty;
    if (index < 0 || index >= static_cast<int>(it->size())) return kEmpty;
    return (*it)[index];
}

// 「登录确认」弹窗等多久自动取消。与安卓端 kWaitingConfirmTimeoutMs 保持一致：
// 二维码票据本身有时效，超过这个时间还没点确认，票据基本已经废了，
// 再挂着弹窗只会挡住下一张码的识别。
constexpr int kWaitingConfirmTimeoutMs = 25000;

// 单个账号的校验结论。启动自检与「扫码后立刻校验」共用同一份判定逻辑，
// 免得两处口径漂移（以前只有自检一处，扫码成功那条路根本不校验）。
struct AccountProbe
{
    bool valid{ false };
    // 没拿到结论（断网/超时/劫持页）。与「明确失效」分开，否则用户一进程序
    // 就是满屏红字，实际是校园网/加速器把 api-takumi 拦了。
    bool unknown{ false };
    QString status{ QStringLiteral("失效") };
};

AccountProbe ProbeAccount(const std::string& type, const std::string& token,
                          const std::string& uid, const std::string& mid)
{
    AccountProbe probe;
    try
    {
        const bool uidValid = !uid.empty() &&
            std::all_of(uid.begin(), uid.end(), [](unsigned char ch) { return std::isdigit(ch) != 0; });
        if (!uidValid) probe.status = QStringLiteral("UID异常");
        else if (type == "官服")
        {
            if (token.empty() || mid.empty())
            {
                probe.status = QStringLiteral("失效");
            }
            else
            {
                switch (CheckStokenState(token, mid))
                {
                case TokenState::Valid:
                    probe.valid = true;
                    probe.status = QStringLiteral("有效");
                    break;
                case TokenState::Invalid:
                    probe.status = QStringLiteral("失效");
                    break;
                case TokenState::Unreachable:
                    probe.unknown = true;
                    probe.status = QStringLiteral("网络异常");
                    break;
                case TokenState::Unknown:
                    // 服务器答复了但没给出可判定结论（接口下线 / 参数不认）。
                    // 这种情况绝不能画成红字「失效」——那会让用户以为账号废了
                    // 去反复重新扫码，而账号其实是好的。
                    probe.unknown = true;
                    probe.status = QStringLiteral("待确认");
                    break;
                }
            }
        }
        else if (type == "崩坏3B服")
        {
            auto r = BSGameSDK::BH3::GetUserInfo(uid, token);
            probe.valid = r.code == 0;
            probe.status = probe.valid ? QStringLiteral("有效") : QStringLiteral("失效");
        }
        else probe.status = QStringLiteral("未知类型");
    }
    catch (const std::exception& e)
    {
        APPLOG_ERROR(std::string("AccountSelfCheck exception, uid=") + uid + ": " + e.what());
        probe.valid = false;
        probe.unknown = true;
        probe.status = QStringLiteral("检测异常");
    }
    catch (...)
    {
        APPLOG_ERROR("AccountSelfCheck unknown exception, uid=" + uid);
        probe.valid = false;
        probe.unknown = true;
        probe.status = QStringLiteral("检测异常");
    }
    return probe;
}
} // namespace

WindowMain::WindowMain(QWidget* parent) :
    QMainWindow(parent),
    t1(this),
    t2(this)
{
    QApplication::setFont(QFont("Microsoft YaHei", 9));
    setupUI();
    connectSignals();
    QThreadPool::globalInstance()->setMaxThreadCount(QThread::idealThreadCount());
    o.start();
    configinitload.start();
}

WindowMain::~WindowMain()
{
    t1.stop();
    t2.stop();
}

void WindowMain::setupUI()
{
    #ifdef VERBOSE_SCAN_LOG
    setWindowTitle("ZuKizZ_MHY_Scanner_TEST  [竞速扫码 + 详细日志]");
#else
    setWindowTitle("ZuKizZ_MHY_Scanner");
#endif
    setMinimumSize(1120, 700);
    setMaximumSize(1120, 700);
    setWindowFlags(windowFlags() & ~Qt::WindowMaximizeButtonHint);
    QWidget* centralWidget = new QWidget(this);
    setCentralWidget(centralWidget);
    QHBoxLayout* mainLayout = new QHBoxLayout(centralWidget);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    QWidget* sidebarWidget = new QWidget(this);
    sidebarWidget->setFixedWidth(190);
    sidebarWidget->setObjectName("sidebar");
    sidebarWidget->setStyleSheet(theme::Sidebar());
    QVBoxLayout* sidebarLayout = new QVBoxLayout(sidebarWidget);
    sidebarLayout->setContentsMargins(0, 0, 0, 0);
    sidebarLayout->setSpacing(0);

    // 侧栏头部：品牌区（渐变图标块 + 名称）
    {
        QWidget* brandBox = new QWidget(sidebarWidget);
        QHBoxLayout* brandLayout = new QHBoxLayout(brandBox);
        brandLayout->setContentsMargins(20, 22, 16, 16);
        brandLayout->setSpacing(10);

        QLabel* mark = new QLabel("Z", brandBox);
        mark->setFixedSize(30, 30);
        mark->setAlignment(Qt::AlignCenter);
        mark->setStyleSheet(
            "QLabel{"
            "  background: qlineargradient(x1:0,y1:0,x2:1,y2:1,"
            "    stop:0 #6366F1, stop:1 #A78BFA);"
            "  color:#FFFFFF; font-size:15px; font-weight:700;"
            "  border-radius:9px;"
            "}");

        QLabel* brand = new QLabel("MHY Scanner", brandBox);
        brand->setStyleSheet(
            "color:#FFFFFF; font-size:13px; font-weight:600;"
            "letter-spacing:0.5px; font-family:'Microsoft YaHei';");

        brandLayout->addWidget(mark);
        brandLayout->addWidget(brand);
        brandLayout->addStretch();
        sidebarLayout->addWidget(brandBox);
    }

    QLabel* logoLabel = new QLabel(
        "<a href='https://space.bilibili.com/521205099' style='color:#8E9BB3;text-decoration:none;'>联系作者</a>",
        sidebarWidget);
    logoLabel->setStyleSheet(
        "color:#8E9BB3;font-size:11px;padding:0 0 14px 0;"
        "font-family:'Microsoft YaHei';");
    logoLabel->setAlignment(Qt::AlignCenter);
    logoLabel->setOpenExternalLinks(true);
    sidebarLayout->addWidget(logoLabel);

    QFrame* sidebarLine = new QFrame(sidebarWidget);
    sidebarLine->setFrameShape(QFrame::HLine);
    sidebarLine->setStyleSheet(theme::SideDivider());
    sidebarLine->setFixedHeight(1);
    sidebarLayout->addWidget(sidebarLine);
    sidebarLayout->addSpacing(5);

    auto makeBtn = [&](const QString& text) -> QPushButton* {
        QPushButton* btn = new QPushButton(text, sidebarWidget);
        btn->setMinimumHeight(42);
        btn->setCheckable(true);
        btn->setStyleSheet(
            theme::SideButton());
        return btn;
    };
    btnHome = makeBtn("主页");
    QPushButton* btnAdd = makeBtn("添加账号");
    QPushButton* btnDelete = makeBtn("删除账号");
    QPushButton* btnConfig = makeBtn("打开配置");
    QPushButton* btnAbout = makeBtn("关于");
    btnHome->setChecked(true);
    sidebarLayout->addWidget(btnHome);
    sidebarLayout->addWidget(btnAdd);
    sidebarLayout->addWidget(btnDelete);
    sidebarLayout->addWidget(btnConfig);
    sidebarLayout->addStretch();

    QFrame* sidebarLine2 = new QFrame(sidebarWidget);
    sidebarLine2->setFrameShape(QFrame::HLine);
    sidebarLine2->setStyleSheet(theme::SideDivider());
    sidebarLine2->setFixedHeight(1);
    sidebarLayout->addWidget(sidebarLine2);

    sidebarLayout->addWidget(btnAbout);
    labelVersion = new QLabel(QString("v%1").arg(ZuKizZ_MHY_Scanner_VERSION), sidebarWidget);
    labelVersion->setStyleSheet(theme::VersionLabel());
    labelVersion->setAlignment(Qt::AlignCenter);
    sidebarLayout->addWidget(labelVersion);
    mainLayout->addWidget(sidebarWidget);

    stackedWidget = new QStackedWidget(this);
    stackedWidget->setStyleSheet(theme::ContentArea());

    // Page 0: Home
    QWidget* homePage = new QWidget(this);
    homePage->setStyleSheet("background: transparent;");
    QVBoxLayout* homeLayout = new QVBoxLayout(homePage);
    homeLayout->setContentsMargins(14, 12, 14, 12);
    homeLayout->setSpacing(8);

    tableWidget = new QTableWidget(homePage);
    tableWidget->setColumnCount(6);
    tableWidget->setHorizontalHeaderLabels({"序号","UID","用户名","类型","状态","备注"});
    tableWidget->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    tableWidget->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    // 列宽：序号/UID/用户名/类型/状态 固定，备注吃掉剩余
    tableWidget->setColumnWidth(0, 52);
    tableWidget->setColumnWidth(1, 124);
    tableWidget->setColumnWidth(2, 112);
    tableWidget->setColumnWidth(3, 82);
    tableWidget->setColumnWidth(4, 82);
    tableWidget->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    tableWidget->horizontalHeader()->setHighlightSections(false);
    tableWidget->verticalHeader()->setVisible(false);
    tableWidget->verticalHeader()->setDefaultSectionSize(30);
    tableWidget->setAlternatingRowColors(true);
    tableWidget->setSelectionBehavior(QAbstractItemView::SelectRows);
    tableWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    tableWidget->setEditTriggers(QAbstractItemView::DoubleClicked);
    tableWidget->setContextMenuPolicy(Qt::CustomContextMenu);
    tableWidget->setShowGrid(false);
    tableWidget->setStyleSheet(theme::Table());
    homeLayout->addWidget(tableWidget, 1);

    // 空状态提示：把它挂到表格视口上居中，跟随尺寸变化自动对齐
    emptyHint = new QLabel(tableWidget->viewport());
    emptyHint->setText(QString::fromUtf8(
        "还没有账号\n点击左侧「添加账号」开始"));
    emptyHint->setAlignment(Qt::AlignCenter);
    emptyHint->setStyleSheet(
        "QLabel{"
        "  color:#B9B2A6; font-size:13px; line-height:1.9;"
        "  font-family:'Microsoft YaHei'; background:transparent;"
        "}");
    emptyHint->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    emptyHint->setGeometry(tableWidget->viewport()->rect());
    emptyHint->show();
    // 视口尺寸变化时让提示跟随（事件过滤器里处理）
    tableWidget->viewport()->installEventFilter(this);

    // Operation area frame
    QFrame* opFrame = new QFrame(homePage);
    opFrame->setStyleSheet(theme::Card());
    {
        // 柔和投影，让操作区从底色上浮起来
        QGraphicsDropShadowEffect* shadow = new QGraphicsDropShadowEffect(opFrame);
        shadow->setBlurRadius(18);
        shadow->setOffset(0, 3);
        shadow->setColor(QColor(70, 90, 130, 26));
        opFrame->setGraphicsEffect(shadow);
    }
    QVBoxLayout* opMainLayout = new QVBoxLayout(opFrame);
    opMainLayout->setContentsMargins(14, 10, 14, 12);
    opMainLayout->setSpacing(10);

    // —— 操作区：2×2 网格 ——
    // 左列＝账号相关，右列＝直播相关。
    // 用 QGridLayout 而不是两个独立 QHBoxLayout，是为了让上下两行的
    // 起始位置天然对齐（右列第二行的复选框与第一行的「平台」同起点）。
    QGridLayout* opGrid = new QGridLayout();
    opGrid->setContentsMargins(0, 0, 0, 0);
    opGrid->setHorizontalSpacing(24);
    opGrid->setVerticalSpacing(10);
    // 左列宽度用「定值」锁定，两行都严格填满同一宽度：
    //   上行 = 标签44 + 8 + 输入框96 + 8 + 按钮92 = 248
    //   下行 = 按钮119 + 10 + 按钮119        = 248
    // 只有所有子控件都定宽，右边缘才能像素级对齐（交给布局自适应会差几像素）。
    constexpr int kLeftCol = 248;
    opGrid->setColumnMinimumWidth(0, kLeftCol);
    opGrid->setColumnStretch(0, 0);
    opGrid->setColumnStretch(1, 1);

    // 左上：用户名 + 设为默认
    QLabel* lblUser = new QLabel("用户名:", opFrame);
    lblUser->setStyleSheet(theme::FieldLabel());
    lblUser->setIndent(0);
    lblUser->setContentsMargins(0, 0, 0, 0);
    lblUser->setFixedWidth(44);
    lineEditUname = new QLineEdit(opFrame);
    lineEditUname->setText("未选中");
    lineEditUname->setReadOnly(true);
    lineEditUname->setFixedWidth(96);
    lineEditUname->setStyleSheet(theme::LineEdit());
    QPushButton* btnSetDefault = new QPushButton("设为默认", opFrame);
    btnSetDefault->setStyleSheet(theme::ButtonPrimary());
    btnSetDefault->setFixedHeight(28);
    btnSetDefault->setFixedWidth(92);

    QHBoxLayout* accRow = new QHBoxLayout();
    accRow->setContentsMargins(0, 0, 0, 0);
    accRow->setSpacing(8);
    accRow->addWidget(lblUser, 0, Qt::AlignVCenter);
    accRow->addWidget(lineEditUname);
    accRow->addWidget(btnSetDefault);
    accRow->addStretch();
    opGrid->addLayout(accRow, 0, 0);

    // 右上：平台 + 房间ID（房间ID 吃掉剩余宽度）
    QLabel* lblPlatform = new QLabel("平台:", opFrame);
    lblPlatform->setStyleSheet(theme::FieldLabel());
    comboBoxPlatform = new QComboBox(opFrame);
    comboBoxPlatform->addItems({ "抖音", "BiliBili" });
    comboBoxPlatform->setStyleSheet(theme::ComboBox());
    comboBoxPlatform->setFixedHeight(28);
    comboBoxPlatform->setMinimumWidth(96);

    QLabel* lblRoom = new QLabel("房间ID:", opFrame);
    lblRoom->setStyleSheet(theme::FieldLabel());
    lineEditLiveId = new QComboBox(opFrame);
    lineEditLiveId->setEditable(true);
    lineEditLiveId->setStyleSheet(theme::ComboBox());
    lineEditLiveId->setFixedHeight(28);
    lineEditLiveId->setMinimumWidth(200);
    if (lineEditLiveId->lineEdit())
    {
        lineEditLiveId->lineEdit()->setPlaceholderText("直播间ID或链接");
        lineEditLiveId->lineEdit()->setClearButtonEnabled(true);
    }

    QHBoxLayout* liveRow = new QHBoxLayout();
    liveRow->setSpacing(8);
    liveRow->addWidget(lblPlatform);
    liveRow->addWidget(comboBoxPlatform);
    liveRow->addSpacing(16);
    liveRow->addWidget(lblRoom);
    liveRow->addWidget(lineEditLiveId, 1);
    opGrid->addLayout(liveRow, 0, 1);

    // 左下：两个启动按钮
    // 用固定宽度作为左列的「基准」——左列宽度由它们决定，
    // 上方的「用户名 + 设为默认」再与之对齐，避免两边互相挤。
    btnStartScreen = new QPushButton("监视屏幕", opFrame);
    btnStartScreen->setCheckable(true);
    btnStartScreen->setFixedHeight(32);
    btnStartScreen->setFixedWidth(119);
    btnStartScreen->setStyleSheet(theme::ButtonMint());
    btnStartStream = new QPushButton("监视直播间", opFrame);
    btnStartStream->setCheckable(true);
    btnStartStream->setFixedHeight(32);
    btnStartStream->setFixedWidth(119);
    btnStartStream->setStyleSheet(theme::ButtonAmber());

    QHBoxLayout* btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 0, 0, 0);
    btnRow->setSpacing(10);
    btnRow->addWidget(btnStartScreen);
    btnRow->addWidget(btnStartStream);
    btnRow->addStretch();
    opGrid->addLayout(btnRow, 1, 0);

    // 右下：三个复选框（起点与上方「平台」一致）
    checkBoxAutoLogin = new CheckItem("自动二次确认", opFrame);
    checkBoxAutoScreen = new CheckItem("启动时自动监视屏幕", opFrame);
    checkBoxAutoExit = new CheckItem("扫码成功后自动退出", opFrame);
    checkBoxAutoLogin->setAccent(QColor("#C46B3F"));
    checkBoxAutoScreen->setAccent(QColor("#C46B3F"));
    checkBoxAutoExit->setAccent(QColor("#C46B3F"));

    QHBoxLayout* chkRow = new QHBoxLayout();
    chkRow->setSpacing(18);
    chkRow->setContentsMargins(0, 0, 0, 0);
    chkRow->addWidget(checkBoxAutoLogin);
    chkRow->addWidget(checkBoxAutoScreen);
    chkRow->addWidget(checkBoxAutoExit);
    chkRow->addStretch();
    opGrid->addLayout(chkRow, 1, 1);

    opMainLayout->addLayout(opGrid);

    // 操作区横向撑满，避免右侧留白
    opFrame->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    homeLayout->addWidget(opFrame);

    // —— 运行状态输出框 ——
    // 以前每扫一次就弹一次 QMessageBox，重复监测时弹窗狂刷、还会抢焦点。
    // 改成常驻日志框：时间 + 事件，只追加不弹窗，滚到底部。
    {
        QFrame* logFrame = new QFrame(homePage);
        logFrame->setObjectName("statusFrame");
        logFrame->setStyleSheet(
            "QFrame#statusFrame{"
            "  background:#FBFAF7;"
            "  border:1px solid #E7E2D8;"
            "  border-radius:10px;"
            "}");
        QVBoxLayout* logLayout = new QVBoxLayout(logFrame);
        logLayout->setContentsMargins(12, 8, 12, 8);
        logLayout->setSpacing(4);

        QHBoxLayout* logHead = new QHBoxLayout();
        logHead->setContentsMargins(0, 0, 0, 0);
        logHead->setSpacing(8);
        QLabel* logTitle = new QLabel("运行状态", logFrame);
        logTitle->setStyleSheet(
            "color:#8A8377; font-size:11px; font-weight:600;"
            "font-family:'Microsoft YaHei'; background:transparent; border:none;");
        logHead->addWidget(logTitle);
        logHead->addStretch();
        QPushButton* btnClearLog = new QPushButton("清空", logFrame);
        btnClearLog->setCursor(Qt::PointingHandCursor);
        btnClearLog->setStyleSheet(
            "QPushButton{"
            "  color:#9A9285; background:transparent; border:none;"
            "  font-size:11px; font-family:'Microsoft YaHei'; padding:0 2px;"
            "}"
            "QPushButton:hover{ color:#C46B3F; }");
        btnClearLog->setFixedHeight(18);
        logHead->addWidget(btnClearLog);
        logLayout->addLayout(logHead);

        statusLog = new QTextEdit(logFrame);
        statusLog->setReadOnly(true);
        statusLog->setFrameShape(QFrame::NoFrame);
        statusLog->setFixedHeight(84);
        statusLog->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        statusLog->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        statusLog->setStyleSheet(
            "QTextEdit{"
            "  background:transparent; border:none;"
            "  color:#57534E; font-size:11px; line-height:1.6;"
            "  font-family:'Microsoft YaHei',Consolas,monospace;"
            "}");
        logLayout->addWidget(statusLog);

        QObject::connect(btnClearLog, &QPushButton::clicked, statusLog, &QTextEdit::clear);
        homeLayout->addWidget(logFrame);
    }

    stackedWidget->addWidget(homePage);

    // Page 1: Delete Account
    QWidget* deletePage = new QWidget(this);
    QVBoxLayout* deleteLayout = new QVBoxLayout(deletePage);
    deleteLayout->setContentsMargins(20, 20, 20, 20);
    deleteLayout->setSpacing(15);
    deleteLayout->addStretch();
    deleteLayout->addWidget(new QLabel("选择要删除的账号:", deletePage), 0, Qt::AlignCenter);
    QTableWidget* deleteTable = new QTableWidget(deletePage);
    deleteTable->setColumnCount(4);
    deleteTable->setHorizontalHeaderLabels({"ID","UID","用户名","类型"});
    deleteTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    deleteTable->verticalHeader()->setVisible(false);
    deleteTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    deleteTable->setSelectionMode(QAbstractItemView::SingleSelection);
    deleteLayout->addWidget(deleteTable);
    QPushButton* confirmDeleteBtn = new QPushButton("确认删除", deletePage);
    confirmDeleteBtn->setStyleSheet(theme::ButtonDanger());
    confirmDeleteBtn->setMaximumWidth(150);
    deleteLayout->addWidget(confirmDeleteBtn, 0, Qt::AlignCenter);
    deleteLayout->addStretch();
    stackedWidget->addWidget(deletePage);

    // Page 2: Add Account (embed WindowLogin, centered)
    QWidget* addPageWrapper = new QWidget(this);
    QHBoxLayout* addWrapperLayout = new QHBoxLayout(addPageWrapper);
    addWrapperLayout->setContentsMargins(0, 0, 0, 0);
    windowLogin = new WindowLogin(addPageWrapper);
    addWrapperLayout->addStretch();
    addWrapperLayout->addWidget(windowLogin);
    addWrapperLayout->addStretch();
    stackedWidget->addWidget(addPageWrapper);

    // Page 3: About
    QWidget* aboutPage = new QWidget(this);
    QVBoxLayout* aboutLayout = new QVBoxLayout(aboutPage);
    aboutLayout->setAlignment(Qt::AlignCenter);
    QLabel* aboutTitle = new QLabel("ZuKizZ_MHY_Scanner", aboutPage);
    aboutTitle->setStyleSheet(theme::AboutTitle());
    aboutTitle->setAlignment(Qt::AlignCenter);
    aboutLayout->addWidget(aboutTitle);
    QLabel* aboutVersion = new QLabel(QString("版本 %1").arg(ZuKizZ_MHY_Scanner_VERSION), aboutPage);
    aboutVersion->setStyleSheet(theme::AboutSub());
    aboutVersion->setAlignment(Qt::AlignCenter);
    aboutLayout->addWidget(aboutVersion);
    QLabel* aboutQt = new QLabel(QString("Qt Version: ") + QT_VERSION_STR, aboutPage);
    aboutQt->setStyleSheet(theme::AboutFaint());
    aboutQt->setAlignment(Qt::AlignCenter);
    aboutLayout->addWidget(aboutQt);
    QLabel* aboutAuthor = new QLabel("<a href='https://space.bilibili.com/521205099'>联系作者 (Bilibili)</a>", aboutPage);
    aboutAuthor->setOpenExternalLinks(true);
    aboutAuthor->setStyleSheet(theme::Link());
    aboutAuthor->setAlignment(Qt::AlignCenter);
    aboutLayout->addWidget(aboutAuthor);
    stackedWidget->addWidget(aboutPage);

    mainLayout->addWidget(stackedWidget);

    // Sidebar button connections - mutual exclusive
    QPushButton* sidebarBtns[] = {btnHome, btnAdd, btnDelete, btnConfig, btnAbout};
    auto clearAllBtns = [sidebarBtns]() {
        for (auto* b : sidebarBtns) b->setChecked(false);
    };
    QObject::connect(btnHome, &QPushButton::clicked, this, [this, clearAllBtns]() { clearAllBtns(); btnHome->setChecked(true); stackedWidget->setCurrentIndex(0); });
    QObject::connect(btnAdd, &QPushButton::clicked, this, [this, clearAllBtns, btnAdd]() {
        if (t1.isRunning() || t2.isRunning()) { QMessageBox::information(this, "错误", "请先停止识别！", QMessageBox::Yes); return; }
        clearAllBtns(); btnAdd->setChecked(true);
        stackedWidget->setCurrentIndex(2);
    });
    QObject::connect(btnDelete, &QPushButton::clicked, this, [this, clearAllBtns, btnDelete, deleteTable]() {
        clearAllBtns(); btnDelete->setChecked(true);
        deleteTable->setRowCount(0);
        // 这里的崩溃是用户第一次看到 302 的地方：之前上界用裸取 num，字段为 null 直接抛。
        // 现在上界走 JsonAccountCount（num 与 account.size() 取小），字段值走 JsonStr。
        const int total = JsonAccountCount(userinfo);
        for (int i = 0; i < total; i++)
        {
            const nlohmann::json& acc = userinfo["account"][i];
            int row = deleteTable->rowCount();
            deleteTable->insertRow(row);
            deleteTable->setItem(row, 0, new QTableWidgetItem(QString("%1").arg(i + 1)));
            deleteTable->setItem(row, 1, new QTableWidgetItem(JsonStr(acc, "uid")));
            deleteTable->setItem(row, 2, new QTableWidgetItem(JsonStr(acc, "name")));
            deleteTable->setItem(row, 3, new QTableWidgetItem(JsonStr(acc, "type")));
        }
        stackedWidget->setCurrentIndex(1);
    });
    QObject::connect(btnConfig, &QPushButton::clicked, this, [clearAllBtns, btnConfig]() {
        clearAllBtns(); btnConfig->setChecked(true);
#ifdef _WIN32
        ShellExecuteW(NULL, L"open", L"config", NULL, NULL, SW_SHOWDEFAULT);
#else
        QDesktopServices::openUrl(QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + "/config"));
#endif
    });
    QObject::connect(btnAbout, &QPushButton::clicked, this, [this, clearAllBtns, btnAbout]() {
        clearAllBtns(); btnAbout->setChecked(true);
        stackedWidget->setCurrentIndex(3);
    });
    QObject::connect(confirmDeleteBtn, &QPushButton::clicked, this, [this, deleteTable]() {
        // 整个删除流程包一层：这里每一步都在动 userinfo 和两个表格，
        // 任何一步抛出去（JSON 类型不对、配置写盘失败、越界）都会让异常穿过
        // Qt 槽 → 冒到事件循环外层 → Windows 错误框 + 进程退出。
        // 关在 catch 里至少能保住进程，并把真实原因写进日志和提示框。
        // 注意所有 return 都留在 try 内：走到 catch 就不能再执行 erase。
        try
        {
            const int row = deleteTable->currentRow();
            if (row < 0) { QMessageBox::information(this, "提示", "没有选择任何账号", QMessageBox::Yes); return; }
            // 行号就是账号下标：表格是一行一个账号顺序填的，第 0 列显示的是 row+1。
            // 以前用 item(row,0)->text().toInt()-1 反推，item 为空时会空指针。
            const int idx = row;
            if (!userinfo.is_object() || !userinfo.contains("account") || !userinfo["account"].is_array()) { QMessageBox::warning(this, "删除失败", "账号列表读取异常，请检查配置文件", QMessageBox::Yes); return; }
            if (idx >= static_cast<int>(userinfo["account"].size())) { QMessageBox::warning(this, "删除失败", "账号列表与界面不同步，请重新打开删除页", QMessageBox::Yes); return; }

            const nlohmann::json& acc = userinfo["account"][idx];
            const QString name = JsonStr(acc, "name");
            if (QMessageBox::information(this, "删除确认", QString("你正在删除账号\n%1").arg(name), QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) return;

            const int num = JsonAccountCount(userinfo);
            const int lastAccount = JsonInt(userinfo, "last_account");
            // num 一律重算，不再做 (int)userinfo["num"] - 1：num 为 null 时那种写法本身就会抛。
            // 先按安全长度减一，erase 之后再和真实数组长度对齐 —— 顺手把历史上
            // 「num 与 account 长度对不上」的错账修好，否则列表会显示不全。
            userinfo["num"] = std::max(0, num - 1);
            if (lastAccount == idx + 1) userinfo["last_account"] = 0;
            else if (lastAccount > idx + 1) userinfo["last_account"] = lastAccount - 1;
            userinfo["account"].erase(idx);
            userinfo["num"] = static_cast<int>(userinfo["account"].size());
            m_config->updateConfig(userinfo.dump());
            if (idx < tableWidget->rowCount()) tableWidget->removeRow(idx);
            if (row < deleteTable->rowCount()) deleteTable->removeRow(row);
            countA = -1;
            lineEditUname->setText("未选中");
            const int remain = JsonAccountCount(userinfo);
            for (int i = 0; i < remain; i++)
                tableWidget->setItem(i, 0, new QTableWidgetItem(QString("%1").arg(i + 1)));
        }
        catch (const std::exception& e)
        {
            APPLOG_ERROR(std::string("delete account failed: ") + e.what());
            QMessageBox::warning(this, "删除失败", QString::fromUtf8("删除账号时出错：%1").arg(QString::fromUtf8(e.what())));
            return;
        }
        catch (...)
        {
            APPLOG_ERROR("delete account failed: unknown exception");
            QMessageBox::warning(this, "删除失败", QString::fromUtf8("删除账号时出错：未知错误"));
            return;
        }
    });
    QObject::connect(btnSetDefault, &QPushButton::clicked, this, &WindowMain::SetDefaultAccount);
    QObject::connect(tableWidget, &QTableWidget::cellClicked, this, &WindowMain::getInfo);
    QObject::connect(tableWidget, &QTableWidget::customContextMenuRequested, this, &WindowMain::onTableRightClicked);
}

void WindowMain::connectSignals()
{
    QObject::connect(windowLogin, &WindowLogin::AddUserInfo, this, [this](const std::string name, const std::string token, const std::string uid, const std::string mid, const std::string type) {
        // 扫码成功 = 拿到了一份新的 access_key，必须落盘并把该行状态列刷成真实结果。
        // 以前这里先用 checkDuplicates 判重、命中就 return：重扫一个已经加过的账号时
        // 新 token 被整条丢掉，配置还是旧 token，表格那一行的状态列也还是上一次自检
        // 留下的红字「失效」—— 用户看到的正是「扫码提示成功，主页仍显示账号失效」。
        // 现在：已存在 → 就地覆盖该行（JSON + 表格），不存在 → 追加一行；
        // 两条路都把新 token 写盘，并立刻对该行跑一次校验。
        const int existing = findAccountRow(uid);
        try
        {
            if (!userinfo.is_object()) userinfo = nlohmann::json::object();
            if (!userinfo.contains("account") || !userinfo["account"].is_array())
                userinfo["account"] = nlohmann::json::array();

            if (existing >= 0 && existing < static_cast<int>(userinfo["account"].size()))
            {
                nlohmann::json& acc = userinfo["account"][existing];
                if (!acc.is_object()) acc = nlohmann::json::object();
                acc["access_key"] = token;
                acc["uid"] = uid;
                acc["name"] = name;
                acc["type"] = type;
                acc["mid"] = mid;
                if (!acc.contains("note") || !acc["note"].is_string()) acc["note"] = "";
            }
            else
            {
                nlohmann::json acc = nlohmann::json::object();
                acc["access_key"] = token;
                acc["uid"] = uid;
                acc["name"] = name;
                acc["type"] = type;
                acc["note"] = "";
                acc["mid"] = mid;
                userinfo["account"].push_back(std::move(acc));
            }
            userinfo["num"] = static_cast<int>(userinfo["account"].size());
            m_config->updateConfig(userinfo.dump());
        }
        catch (const std::exception& e)
        {
            APPLOG_ERROR(std::string("add account failed: ") + e.what());
            QMessageBox::warning(this, "添加失败",
                                 QString::fromUtf8("账号写入配置失败：%1").arg(QString::fromUtf8(e.what())),
                                 QMessageBox::Yes);
            return;
        }
        catch (...)
        {
            APPLOG_ERROR("add account failed: unknown exception");
            QMessageBox::warning(this, "添加失败", QString::fromUtf8("账号写入配置失败：未知错误"), QMessageBox::Yes);
            return;
        }

        // 表格跟着 JSON 走：老账号就地改可见字段，新账号才插行。
        int row = existing;
        if (existing >= 0 && existing < tableWidget->rowCount())
        {
            if (QTableWidgetItem* it = tableWidget->item(row, 1)) it->setText(QString::fromStdString(uid));
            if (QTableWidgetItem* it = tableWidget->item(row, 2)) it->setText(QString::fromStdString(name));
            if (QTableWidgetItem* it = tableWidget->item(row, 3)) it->setText(QString::fromStdString(type));
        }
        else
        {
            insertTableItems(QString::fromStdString(uid), QString::fromStdString(name), QString::fromStdString(type), "");
            row = tableWidget->rowCount() - 1;
        }

        countA = row;
        if (row >= 0 && row < tableWidget->rowCount())
        {
            tableWidget->setCurrentCell(row, 0);
            if (QTableWidgetItem* it = tableWidget->item(row, 4))
            {
                it->setText(QStringLiteral("检测中"));
                it->setForeground(QColor(80, 80, 80));
            }
            // 关键一步：扫码成功后立刻校验这一行，状态列不再是启动时留下的旧值。
            checkAccountRow(row, type, token, uid, mid);
        }
        lineEditUname->setText(QString::fromStdString(name));

        QMessageBox::information(this, "提示",
                                 existing >= 0 ? QStringLiteral("账号已更新，正在重新校验登录状态")
                                               : QStringLiteral("添加成功，正在校验登录状态"),
                                 QMessageBox::Yes);
        for (auto* child : findChildren<QPushButton*>()) {
            if (child->isCheckable()) child->setChecked(false);
        }
        btnHome->setChecked(true);
        stackedWidget->setCurrentIndex(0);
    });
    QObject::connect(btnStartScreen, &QPushButton::clicked, this, &WindowMain::onStartScreen);
    QObject::connect(btnStartStream, &QPushButton::clicked, this, &WindowMain::onStartStream);
    QObject::connect(this, &WindowMain::StopScanner, this, &WindowMain::pBtStop);
    QObject::connect(this, &WindowMain::StartScanScreen, this, [this]() { btnStartScreen->setText("监视屏幕中"); btnStartScreen->setEnabled(true); });
    QObject::connect(this, &WindowMain::StartScanLive, this, [this]() { btnStartStream->setText("监视直播中"); btnStartStream->setEnabled(true); });
    QObject::connect(this, &WindowMain::AccountError, this, [this]() { failure(); pBtStop(); });
    QObject::connect(this, &WindowMain::LiveStreamLinkError, this, [this](LiveStreamStatus s) { liveIdError(s); });
    QObject::connect(this, &WindowMain::AccountNotSelected, this, [this]() { QMessageBox::information(this, "提示", "没有选择任何账号", QMessageBox::Yes); pBtStop(); });
    QObject::connect(checkBoxAutoScreen, &QAbstractButton::toggled, this, [this](){ onAutoScreen(); });
    QObject::connect(checkBoxAutoExit, &QAbstractButton::toggled, this, [this](){ onAutoExit(); });
    QObject::connect(checkBoxAutoLogin, &QAbstractButton::toggled, this, [this](){ onAutoLogin(); });
    QObject::connect(&t1, &QRCodeForScreen::loginResults, this, &WindowMain::islogin);
    QObject::connect(&t1, &QRCodeForScreen::loginConfirm, this, &WindowMain::loginConfirmTip);
    QObject::connect(&t1, &QRCodeForScreen::statusText, this, &WindowMain::appendStatus);

    QObject::connect(&t2, &QRCodeForStream::loginResults, this, &WindowMain::islogin);
    QObject::connect(&t2, &QRCodeForStream::loginConfirm, this, &WindowMain::loginConfirmTip);
    QObject::connect(&t2, &QRCodeForStream::statusText, this, &WindowMain::appendStatus);
    QObject::connect(&configinitload, &configInitLoad::userinfoTrue, this, &WindowMain::configInitUpdate);
    QObject::connect(tableWidget, &QTableWidget::itemChanged, this, &WindowMain::updateNote);
    if (lineEditLiveId->lineEdit())
    {
        QObject::connect(lineEditLiveId->lineEdit(), &QLineEdit::editingFinished, this, [this]() {
            // 手动编辑完成时也把当前平台绑到这条记录上
            saveLiveRoomId(lineEditLiveId->currentText(), comboBoxPlatform->currentIndex());
        });
    }
}

void WindowMain::onTableRightClicked(const QPoint& pos)
{
    QTableWidgetItem* item = tableWidget->itemAt(pos);
    if (!item) return;
    int row = tableWidget->row(item);
    QMenu menu(this);
    QAction* copyAction = menu.addAction("复制Cookie");
    QObject::connect(copyAction, &QAction::triggered, this, [this, row]() { copyEntireRow(row); });
    menu.addSeparator();
    QAction* setDefaultAction = menu.addAction("设为默认账号");
    QObject::connect(setDefaultAction, &QAction::triggered, this, [this, row]() {
        countA = row;
        lineEditUname->setText(tableWidget->item(row, 2)->text());
        SetDefaultAccount();
    });
    menu.exec(tableWidget->mapToGlobal(pos) + QPoint(0, 25));
}

void WindowMain::refreshLiveRoomIds()
{
    const QString cur = lineEditLiveId->currentText().trimmed();
    QString saved;
    lineEditLiveId->blockSignals(true);
    lineEditLiveId->clear();
    if (userinfo.contains("live_room_ids") && userinfo["live_room_ids"].is_array())
    {
        for (const auto& item : userinfo["live_room_ids"])
        {
            if (!item.is_string()) continue;
            QString id = QString::fromStdString(item.get<std::string>()).trimmed();
            if (!id.isEmpty() && lineEditLiveId->findText(id) < 0) lineEditLiveId->addItem(id);
        }
    }
    if (userinfo.contains("live_room_id") && userinfo["live_room_id"].is_string())
        saved = QString::fromStdString(userinfo["live_room_id"].get<std::string>()).trimmed();
    if (!cur.isEmpty()) lineEditLiveId->setCurrentText(cur);
    else if (!saved.isEmpty()) lineEditLiveId->setCurrentText(saved);
    lineEditLiveId->blockSignals(false);
    applySavedPlatform(lineEditLiveId->currentText().trimmed());
}

// 把「当前输入框里的内容」对应的平台同步到下拉框。
// live_room_platforms 存的是 roomId -> 平台下标；旧配置没有这张表时，
// 若文本本身是链接就按链接猜，否则保持用户当前选择。
void WindowMain::applySavedPlatform(const QString& text)
{
    if (text.isEmpty() || comboBoxPlatform == nullptr) return;

    QString key = text;
    int platformIndex = -1;
    if (userinfo.contains("live_room_platforms") && userinfo["live_room_platforms"].is_object())
    {
        const auto& map = userinfo["live_room_platforms"];
        // 1) 直接命中（输入框存的就是房间号）
        if (map.contains(text.toStdString()) && map[text.toStdString()].is_number_integer())
        {
            platformIndex = map[text.toStdString()].get<int>();
        }
        // 2) 输入框是链接 → 先抽出房间号再查表
        if (platformIndex < 0)
        {
            const std::string rid = ExtractRoomID(text.toStdString());
            if (!rid.empty() && map.contains(rid) && map[rid].is_number_integer())
            {
                platformIndex = map[rid].get<int>();
            }
        }
    }
    if (platformIndex < 0)
    {
        // 没有平台记录：链接自带平台信息时按链接走，纯数字则不动下拉框
        const std::string lowered = [&] {
            std::string s = text.toStdString();
            std::transform(s.begin(), s.end(), s.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }();
        const bool looksDouyin = lowered.find("douyin") != std::string::npos
                              || lowered.find("amemv") != std::string::npos;
        const bool looksBili = lowered.find("bilibili") != std::string::npos
                            || lowered.find("b23.tv") != std::string::npos;
        if (looksBili && !looksDouyin) platformIndex = 1;
        else if (looksDouyin && !looksBili) platformIndex = 0;
    }
    if (platformIndex < 0 || platformIndex > comboBoxPlatform->count() - 1) return;
    if (comboBoxPlatform->currentIndex() != platformIndex)
    {
        QSignalBlocker b(comboBoxPlatform);
        comboBoxPlatform->setCurrentIndex(platformIndex);
    }
}

void WindowMain::saveLiveRoomId(const QString& roomId, int platformIndex)
{
    QString text = roomId.trimmed();
    if (text.isEmpty()) return;
    try {
        if (!userinfo.is_object()) userinfo = nlohmann::json::parse(m_config->getConfig());
        std::string id = text.toStdString();
        userinfo["live_room_id"] = id;
        if (!userinfo.contains("live_room_ids") || !userinfo["live_room_ids"].is_array())
            userinfo["live_room_ids"] = nlohmann::json::array();
        auto& ids = userinfo["live_room_ids"];
        for (auto it = ids.begin(); it != ids.end();)
        {
            if (it->is_string() && it->get<std::string>() == id) it = ids.erase(it);
            else ++it;
        }
        ids.insert(ids.begin(), id);
        while (ids.size() > 5) ids.erase(ids.end() - 1);

        // —— 房间号与平台绑定 ——
        // 以前只存房间号文本，纯数字无法自证平台。下次点「监视」时
        // 平台完全取下拉框，一旦下拉框停在另一个平台，数字就被送进
        // 错误的接口（B 站 room_init 对抖音 web_rid 返回 60004）→「直播间不存在」。
        if (platformIndex >= 0)
        {
            const std::string rid = ExtractRoomID(id);
            const std::string keyId = rid.empty() ? id : rid;
            if (!userinfo.contains("live_room_platforms") || !userinfo["live_room_platforms"].is_object())
                userinfo["live_room_platforms"] = nlohmann::json::object();
            userinfo["live_room_platforms"][keyId] = platformIndex;
            userinfo["live_room_platform"] = platformIndex;
        }
        m_config->updateConfig(userinfo.dump());
        refreshLiveRoomIds();
    } catch (...) {}
}

void WindowMain::setAccountCheckStatus(int row, bool valid, const QString& status, bool unknown)
{
    if (row < 0 || row >= tableWidget->rowCount()) return;
    QTableWidgetItem* item = tableWidget->item(row, 4);
    if (!item) return;
    item->setText(status);
    // 三档颜色：绿=确认可用，橙=没查成（网络问题/接口不再给出结论，都不是
    // 账号的问题），红=服务器明确答复登录状态失效（retcode -100）。
    if (valid) item->setForeground(QColor(0, 130, 0));
    else if (unknown) item->setForeground(QColor(200, 120, 0));
    else item->setForeground(QColor(220, 0, 0));
}

void WindowMain::startAccountSelfCheck()
{
    if (!userinfo.contains("account") || !userinfo["account"].is_array()) return;
    std::vector<std::tuple<int, std::string, std::string, std::string, std::string>> accounts;
    // 原来的 std::min(userinfo.value("num", 0), size) 里 num 是字符串时 .value() 会抛，
    // 走 JsonAccountCount 一个函数把「null / 类型不对 / 比数组长」三种情况一起兜住。
    const int cnt = JsonAccountCount(userinfo);
    accounts.reserve(cnt);
    for (int i = 0; i < cnt; ++i)
    {
        QTableWidgetItem* s = tableWidget->item(i, 4);
        if (s) { s->setText("检测中"); s->setForeground(QColor(80, 80, 80)); }
        // a.value("type", ...) 看着安全，其实字段是 null 时同样抛 302（value() 只在 key 缺失时用默认值）。
        const nlohmann::json& a = JsonAccountAt(userinfo, i);
        accounts.emplace_back(i, JsonStr(a, "type").toStdString(), JsonStr(a, "access_key").toStdString(), JsonStr(a, "uid").toStdString(), JsonStr(a, "mid").toStdString());
    }
    QPointer<WindowMain> self(this);
    QThreadPool::globalInstance()->start([self, accs = std::move(accounts)] {
        for (const auto& [row, type, token, uid, mid] : accs)
        {
            if (!self) return;
            const AccountProbe probe = ProbeAccount(type, token, uid, mid);
            QMetaObject::invokeMethod(self.data(), [self, row, valid = probe.valid, unknown = probe.unknown, status = probe.status]() { if (self) self->setAccountCheckStatus(row, valid, status, unknown); }, Qt::QueuedConnection);
        }
    });
}

void WindowMain::checkAccountRow(int row, const std::string& type, const std::string& token,
                                 const std::string& uid, const std::string& mid)
{
    // 与 startAccountSelfCheck 共用同一套判定（ProbeAccount），
    // 区别只在于：只校验这一行、不遍历整张表，扫码成功后可以立刻调用。
    if (row < 0) return;
    QPointer<WindowMain> self(this);
    QThreadPool::globalInstance()->start([self, row, type, token, uid, mid] {
        const AccountProbe probe = ProbeAccount(type, token, uid, mid);
        QMetaObject::invokeMethod(self.data(), [self, row, valid = probe.valid, unknown = probe.unknown, status = probe.status]() { if (self) self->setAccountCheckStatus(row, valid, status, unknown); }, Qt::QueuedConnection);
    });
}

void WindowMain::insertTableItems(QString uid, QString userName, QString type, QString notes)
{
    const int n = tableWidget->rowCount();
    tableWidget->insertRow(n);

    // 表头是左对齐，数据也统一左对齐并保留同样的左边距，
    // 否则表头文字会贴在列的居中位置、数据贴在左侧，看起来是错位的。
    auto makeCell = [](const QString& text) {
        QTableWidgetItem* item = new QTableWidgetItem(text);
        item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        return item;
    };

    tableWidget->setItem(n, 0, makeCell(QString::number(n + 1)));
    tableWidget->setItem(n, 1, makeCell(uid));
    tableWidget->setItem(n, 2, makeCell(userName));
    tableWidget->setItem(n, 3, makeCell(type));
    tableWidget->setItem(n, 4, makeCell("未检测"));
    tableWidget->setItem(n, 5, makeCell(notes));

    // 前 5 列只读；备注列允许双击编辑
    for (int i = 0; i < 5; ++i)
    {
        tableWidget->item(n, i)->setFlags(tableWidget->item(n, i)->flags() & ~Qt::ItemIsEditable);
    }

    // 状态列按有效性着色（有效=绿、失效=红），由 setAccountCheckStatus 覆盖
    if (emptyHint)
    {
        emptyHint->setVisible(false);
    }
}

void WindowMain::AddAccount()
{
    if (t1.isRunning() || t2.isRunning()) { QMessageBox::information(this, "错误", "请先停止识别！", QMessageBox::Yes); return; }
    stackedWidget->setCurrentIndex(2);
}

void WindowMain::onStartScreen(bool clicked)
{

    btnStartScreen->setEnabled(false);
    btnStartStream->setEnabled(false);
    btnStartScreen->setText("加载中。。。");
    QApplication::processEvents();
    QPointer<WindowMain> self(this);
    QThreadPool::globalInstance()->start([self, clicked]() {
        // 这个任务在网络校验上会阻塞几秒，期间用户完全可能把窗口关掉。
        // 裸 this 捕获（原来就是）在那种情况下等于拿悬垂指针去读 countA /
        // userinfo / t1 —— 这正是「用一会儿就崩溃」的一类现场。
        if (!self) return;
        if (!clicked) { Q_EMIT self->StopScanner(); return; }
        if (self->countA == -1) { Q_EMIT self->AccountNotSelected(); return; }
        // 这里原来直接 std::string type = userinfo["account"][countA]["type"]：
        // 字段为 null → 302；countA 越界 → 断言。取账号全部改走 JsonAccountAt + JsonStr。
        const nlohmann::json& acc = JsonAccountAt(self->userinfo, self->countA);
        if (!acc.is_object()) { Q_EMIT self->AccountError(); return; }
        const std::string type = JsonStr(acc, "type").toStdString();
        if (type == "官服")
        {
            std::string stoken = JsonStr(acc, "access_key").toStdString();
            std::string uid = JsonStr(acc, "uid").toStdString();
            std::string mid = JsonStr(acc, "mid").toStdString();
            // 只有服务器明确说 token 废了（-100）才拦；连不上服务器、或服务器
            // 没给出可判定结论（接口下线）都不是账号的问题，记一行提示照常
            // 往下走 —— 该失败会在真正的接口调用处失败。
            const TokenState state = CheckStokenState(stoken, mid);
            if (state == TokenState::Invalid) { Q_EMIT self->AccountError(); return; }
            if (state == TokenState::Unreachable)
                AppLog::Warn("start scan: token check unreachable, proceeding anyway");
            else if (state == TokenState::Unknown)
                AppLog::Warn("start scan: token check inconclusive, proceeding anyway");
            self->t1.setServerType(ServerType::Official);
            self->t1.setLoginInfo1(uid, stoken, mid);
        }
        else if (type == "崩坏3B服")
        {
            std::string stoken = JsonStr(acc, "access_key").toStdString();
            std::string uid = JsonStr(acc, "uid").toStdString();
            auto result{ BSGameSDK::BH3::GetUserInfo(uid, stoken) };
            if (result.code != 0) { Q_EMIT self->AccountError(); return; }
            self->t1.setServerType(ServerType::BH3_BiliBili);
            self->t1.setLoginInfo(uid, stoken, result.uname);
        }
        // startScan() 现在返回 bool：false = 上一轮的识别线程 wait 超时后仍没退干净。
        // 这里不再让它去 terminate() 强杀线程（那是崩溃根因），而是拒绝启动这一轮。
        // 注意：上面那组 setServerType / setLoginInfo 仍在 startScan() 之前无条件执行，
        // 若上一轮线程还活着，这些写入会与正在读它们的 worker 并发（既有行为，此处未改）。
        if (!self->t1.startScan())
        {
            self->appendStatus(QString::fromUtf8("上一轮识别仍在停止中，请稍候再试"));
            // 这个 lambda 跑在 QThreadPool 工作线程，QMessageBox 必须排回 GUI 线程再弹；
            // 先发 StopScanner（已连到 pBtStop），把卡在「加载中。。。」的按钮复位，
            // 否则拒绝启动之后按钮一直是 disabled，用户再也点不动。
            Q_EMIT self->StopScanner();
            QMetaObject::invokeMethod(self.data(), [self]() {
                if (!self) return;
                QMessageBox::information(self.data(), QString::fromUtf8("提示"),
                                         QString::fromUtf8("上一次识别还在停止中，请等一两秒再点。"),
                                         QMessageBox::Yes);
            }, Qt::QueuedConnection);
            return;
        }
        Q_EMIT self->StartScanScreen();
        self->appendStatus("开始监视屏幕，等待二维码…");
    });
}

void WindowMain::onStartStream(bool clicked)
{

    btnStartScreen->setEnabled(false);
    btnStartStream->setEnabled(false);
    btnStartStream->setText("加载中。。。");
    QApplication::processEvents();

    // —— 关键：把「用户输入的原文」归一化成纯房间号，并按链接推断平台 ——
    // 之前这里直接把原文传给取流层，粘贴链接就会整条塞进 web_rid / id 参数，
    // 服务端判为「直播间不存在」。归一化必须在这一层完成。
    const QString rawText = lineEditLiveId->currentText().trimmed();
    const std::string rawInput = rawText.toStdString();

    if (clicked && rawInput.empty())
    {
        pBtStop();
        QMessageBox::information(this, "提示", "请先填写直播间 ID 或链接", QMessageBox::Yes);
        return;
    }

    // 短链需要在后台展开，放到线程里做，避免卡住界面
    if (clicked && IsShortLinkInput(rawInput))
    {
        pBtStop();
        QMessageBox::information(this, "提示",
            "请等待短链解析完成后再点击；\n也可以直接填写直播间数字 ID",
            QMessageBox::Yes);
        return;
    }

    // 归一化只做一次（ExtractRoomID 里有一串正则 + 可能的短链展开）
    const std::string parsedRoomId = ExtractRoomID(rawInput);

    if (clicked)
    {
        if (parsedRoomId.empty())
        {
            pBtStop();
            // 日志模式：解析失败不再弹窗打断，只写一行状态
            appendStatus("无法从输入中解析出直播间号，请检查链接是否完整，或直接填写纯数字房间号");
            return;
        }
    }

    // 用归一化后的房间号（只解析一次，之前这里重复跑了整套正则）
    const std::string roomId = parsedRoomId;

    // 平台以链接为准；纯数字时沿用下拉框选择
    LivePlatform platform = static_cast<LivePlatform>(comboBoxPlatform->currentIndex());
    {
        const std::string lowered = [&] {
            std::string s = rawInput;
            std::transform(s.begin(), s.end(), s.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }();
        const bool looksDouyin = lowered.find("douyin") != std::string::npos
                              || lowered.find("amemv") != std::string::npos;
        const bool looksBili = lowered.find("bilibili") != std::string::npos
                            || lowered.find("b23.tv") != std::string::npos;
        if (looksDouyin && !looksBili)
        {
            platform = LivePlatform::Douyin;
            if (comboBoxPlatform->currentIndex() != 0)
            {
                QSignalBlocker b(comboBoxPlatform);
                comboBoxPlatform->setCurrentIndex(0);
            }
        }
        else if (looksBili && !looksDouyin)
        {
            platform = LivePlatform::BiliBili;
            if (comboBoxPlatform->currentIndex() != 1)
            {
                QSignalBlocker b(comboBoxPlatform);
                comboBoxPlatform->setCurrentIndex(1);
            }
        }
    }

    // —— 输入框回写策略 ——
    // 以前无论输入什么都会把输入框塞成纯数字，链接原文就丢了。
    // 副作用：下次点「监视」只剩一串数字，平台只能靠下拉框猜，
    // 一旦下拉框停在另一个平台就报「直播间不存在」。
    // 现在只保留原文；只有本来就填数字时才回写（等于做一次 trim/规范化）。
    // 平台则按房间号绑定持久化，历史项恢复时能自证平台。
    if (clicked && !roomId.empty() && rawText == QString::fromStdString(roomId))
    {
        saveLiveRoomId(QString::fromStdString(roomId), static_cast<int>(platform));
    }
    else if (clicked && !roomId.empty())
    {
        // 链接输入：保存原文 + 平台，输入框保持用户填的链接
        saveLiveRoomId(rawText, static_cast<int>(platform));
    }

    QPointer<WindowMain> self(this);
    QThreadPool::globalInstance()->start([self, clicked, platform, roomId]() {
        // 同 onStartScreen：这条链要拉推流地址，耗时更长，窗口被关掉的窗口期更大。
        if (!self) return;
        if (!clicked) { Q_EMIT self->StopScanner(); return; }
        if (self->countA == -1) { Q_EMIT self->AccountNotSelected(); return; }
        self->appendStatus(QStringLiteral("正在获取直播间 %1 的推流地址…").arg(QString::fromStdString(roomId)));
        std::string stream_link;
        std::map<std::string, std::string> heards;
        if (!self->GetStreamLink(platform, roomId, stream_link, heards))
        {
            self->appendStatus("获取推流地址失败，已停止");
            Q_EMIT self->StopScanner();
            return;
        }
        self->t2.setUrl(stream_link, heards);
        self->appendStatus("推流地址已获取，正在初始化解码…");
        const nlohmann::json& acc = JsonAccountAt(self->userinfo, self->countA);
        if (!acc.is_object()) { Q_EMIT self->AccountError(); return; }
        const std::string type = JsonStr(acc, "type").toStdString();
        if (type == "官服")
        {
            std::string stoken = JsonStr(acc, "access_key").toStdString();
            std::string uid = JsonStr(acc, "uid").toStdString();
            std::string mid = JsonStr(acc, "mid").toStdString();
            const TokenState state = CheckStokenState(stoken, mid);
            if (state == TokenState::Invalid) { Q_EMIT self->AccountError(); return; }
            if (state == TokenState::Unreachable)
                AppLog::Warn("start stream: token check unreachable, proceeding anyway");
            else if (state == TokenState::Unknown)
                AppLog::Warn("start stream: token check inconclusive, proceeding anyway");
            self->t2.setServerType(ServerType::Official);
            self->t2.setLoginInfo1(uid, stoken, mid);
        }
        else if (type == "崩坏3B服")
        {
            std::string stoken = JsonStr(acc, "access_key").toStdString();
            std::string uid = JsonStr(acc, "uid").toStdString();
            auto result{ BSGameSDK::BH3::GetUserInfo(uid, stoken) };
            if (result.code != 0) { Q_EMIT self->AccountError(); return; }
            self->t2.setServerType(ServerType::BH3_BiliBili);
            self->t2.setLoginInfo(uid, stoken, result.uname);
        }
        // 必须用 startScan()：直接 start() 时如果上一轮的解码线程还没退干净，
        // Qt 会静默丢弃这次启动 —— 表现就是「监视完一个直播间，第二个没反应」。
        // 现在它返回 bool：false = 上一轮解码线程 wait 超时仍存活，这一轮直接放弃，
        // 不再走 terminate() 强杀（强杀是已确证的崩溃根因）。
        // 注意：上面的 setUrl / setServerType / setLoginInfo 都发生在 startScan() 之前，
        // 而它们写的是 t2 的成员、t2 的 worker 线程可能仍在读同一批成员（尤其是
        // 上一轮 stop() 之后尚未退出的解码线程）。这属于既有行为，本处只做标注不改顺序：
        // 要彻底消除，需要 setter 自己拿 isRunning() 做互斥，属于 QRCodeForStream 的 lane。
        if (!self->t2.startScan())
        {
            self->appendStatus(QString::fromUtf8("上一轮识别仍在停止中，请稍候再试"));
            // 同 onStartScreen：QMessageBox 排回 GUI 线程；StopScanner 负责把
            // 「加载中。。。」的按钮状态复位，否则用户被卡在一个 disabled 的按钮上。
            Q_EMIT self->StopScanner();
            QMetaObject::invokeMethod(self.data(), [self]() {
                if (!self) return;
                QMessageBox::information(self.data(), QString::fromUtf8("提示"),
                                         QString::fromUtf8("上一次识别还在停止中，请等一两秒再点。"),
                                         QMessageBox::Yes);
            }, Qt::QueuedConnection);
            return;
        }
        Q_EMIT self->StartScanLive();
    });
}

void WindowMain::closeEvent(QCloseEvent*)
{
    saveLiveRoomId(lineEditLiveId->currentText(), comboBoxPlatform->currentIndex());
    t1.stop();
    t2.stop();
}
void WindowMain::showEvent(QShowEvent*)
{
}

bool WindowMain::eventFilter(QObject* obj, QEvent* ev)
{
    // 空状态提示跟随表格视口尺寸
    if (tableWidget && obj == tableWidget->viewport() && ev->type() == QEvent::Resize)
    {
        if (emptyHint)
        {
            emptyHint->setGeometry(tableWidget->viewport()->rect());
        }
    }
    return QMainWindow::eventFilter(obj, ev);
}

void WindowMain::islogin(const ScanRet ret)
{
    // —— 日志模式 ——
    // 以前每扫一次都弹一个 QMessageBox：重复监测时弹窗狂刷、抢焦点，
    // 扫不上还会把整个监视停掉。现在常规事件只写「运行状态」框，
    // 只有真正需要用户处理的终止性错误才弹窗。
    switch (ret)
    {
    case ScanRet::FAILURE_1:
        // 扫不上就继续扫：不停流、不弹窗，只记一行。
        appendStatus("二维码识别失败，继续识别…");
        return;
    case ScanRet::FAILURE_2:
        // 二次确认失败也一样：码已经扫到了，直播流没理由跟着停，用户还能再扫一次。
        // 原来这里会走到尾部的 pBtStop()，等于失败一次就把监视关掉。
        appendStatus("扫码二次确认失败，继续监视直播间…");
        return;
    case ScanRet::SUCCESS:
        // 关键改动：扫码成功不等于要停流。原来这条文案就叫「已断开直播流」，
        // 尾部又无条件 pBtStop()，于是用户刚扫上码，监视就没了。
        // 现在只记一行状态，流的去留交给下面的「只有真断流才停」判断。
        appendStatus("扫码成功，继续监视直播间…");
        // 自动登录（auto_login）成功时不会经过 loginConfirmTip，闸门从头到尾没人放开，
        // 于是下一张码会被挡在解码线程外。这里兜一下；clearWaitingConfirm 幂等，
        // 手动确认路径已经放开过的话再调一次也没有副作用。
        t2.clearWaitingConfirm();
        break;
    case ScanRet::LIVESTOP:
        appendStatus("直播中断，监视结束");
        break;
    case ScanRet::STREAMERROR:
    {
        QString detail = QString::fromUtf8("直播流初始化失败");
        if (!t2.initError().empty())
            detail += QString::fromUtf8("：") + QString::fromStdString(t2.initError());
        appendStatus(detail + "，监视结束");
        break;
    }
    default:
        break;
    }

    // auto_exit 是「扫码成功后自动退出」开关。这里不能写 (bool)userinfo["auto_exit"]：
    // 字段为 null 时连 bool 转换都会抛 302 —— 扫上码之后崩在退出判断上，
    // 正是用户看到的「扫到了，然后进程没了」。JsonInt 把 null / bool / 0-1 一起兜住。
    if (ret == ScanRet::SUCCESS && JsonInt(userinfo, "auto_exit", 0) != 0) exit(0);

    // 只有「流本身已经没了」才停：LIVESTOP（断流/下播）和 STREAMERROR（初始化失败）
    // 之后 t2 已经自己退出了，UI 再不复位按钮就会一直显示「监视直播中」。
    // SUCCESS 故意不在这里停 —— 停了就等于放弃继续监视。
    if (ret == ScanRet::LIVESTOP || ret == ScanRet::STREAMERROR)
        pBtStop();

    // 扫到码要把窗口提到前台：用户此时正在手机上等着确认登录。
    SetWindowToFront();

    // 成功只写状态框，不再 new 一个 QMessageBox 挂在堆上 show()（既抢焦点又不释放）。
    // 剩下两种是真终止，必须让用户看到原因。
    if (ret != ScanRet::LIVESTOP && ret != ScanRet::STREAMERROR) return;

    QMessageBox* mb = new QMessageBox(this);
    mb->setAttribute(Qt::WA_DeleteOnClose);
    if (ret == ScanRet::STREAMERROR)
    {
        QString detail = QString::fromUtf8("直播流初始化失败!");
        if (!t2.initError().empty())
        {
            detail += QString::fromUtf8("\n\n原因: ") + QString::fromStdString(t2.initError());
        }
        else
        {
            detail += QString::fromUtf8("\n\n常见原因:\n"
                                        "· 直播间未开播（点监视前请确认已在直播）\n"
                                        "· 直播已结束或中途下播\n"
                                        "· 网络无法连到 B 站 CDN");
        }
        detail += QString::fromUtf8("\n\n详情见 logs 目录最新日志。");
        mb->setText(detail);
    }
    else
    {
        mb->setText("直播中断!");
    }
    mb->setIcon(QMessageBox::Information);
    mb->addButton(QMessageBox::Yes);
    mb->show();
}

void WindowMain::loginConfirmTip(const GameType gameType, bool b)
{
    QString info = "正在使用账号" + lineEditUname->text();
    switch (gameType)
    {
    case GameType::Honkai3: info += "\n登录崩坏3\n"; break;
    case GameType::Honkai3_BiliBili: info += "\n登录BiliBili崩坏3\n"; break;
    case GameType::Genshin: info += "\n登录原神\n"; break;
    case GameType::HonkaiStarRail: info += "\n登录星穹铁道\n"; break;
    case GameType::ZenlessZoneZero: info += "\n登录绝区零\n"; break;
    default: break;
    }
    SetWindowToFront();

    // —— 非阻塞确认框 ——
    // 以前是栈上 QMessageBox + mb.exec()：exec() 会开一个嵌套事件循环，
    // 把这期间所有跨线程信号都压在队列里；更要命的是 exec() 返回后无条件
    // pBtStop()，用户点「取消」也把监视关掉。现在改成堆上非模态框：
    // 不阻塞事件循环，三个出口（登录 / 取消 / 超时）各自决定要不要继续。
    QMessageBox* mb = new QMessageBox(this);
    mb->setAttribute(Qt::WA_DeleteOnClose);
    mb->setWindowTitle("登录确认");
    mb->setText(info + "确认登录？");
    mb->setWindowModality(Qt::NonModal);
    QAbstractButton* yesBtn = mb->addButton("登录", QMessageBox::YesRole);
    QAbstractButton* noBtn = mb->addButton("取消", QMessageBox::NoRole);

    // 三条出口（按钮、关窗、超时）只能生效一次：谁先到谁说了算，
    // 否则超时和点击可能各跑一次 continueLastLogin，把同一张码提交两遍。
    auto settled = std::make_shared<bool>(false);

    QTimer* timer = new QTimer(mb);
    timer->setSingleShot(true);
    // 与安卓端 kWaitingConfirmTimeoutMs 对齐：二维码票据本身有有效期，
    // 留在这里等用户点确认超过 25 秒，票据多半已经过期，再等只是挡住下一张码。
    timer->setInterval(kWaitingConfirmTimeoutMs);

    // 弹窗带 WA_DeleteOnClose，随时可能先于这些 lambda 被销毁，
    // 因此一律用 QPointer 持有再解引用，不能留裸指针在回调里。
    QPointer<QMessageBox> mbGuard(mb);
    QPointer<QTimer> timerGuard(timer);
    auto cancel = [this, mbGuard, timerGuard, settled, b](const QString& why) {
        if (*settled) return;
        *settled = true;
        if (timerGuard) timerGuard->stop();
        appendStatus(why);
        // 放开解码侧的等待确认闸门：闸门为 true 期间 decode 线程不收新票据，
        // 用户取消后不放开，下一张码永远进不来，只能干等到超时。
        // 只对直播流（t2）调用 —— QRCodeForScreen 没有这个方法。
        if (!b) t2.clearWaitingConfirm();
        if (mbGuard) mbGuard->close();
    };
    QObject::connect(noBtn, &QAbstractButton::clicked, this, [cancel]() {
        cancel(QString::fromUtf8("已取消确认，继续监视直播间…"));
    });
    QObject::connect(timer, &QTimer::timeout, this, [cancel, ms = kWaitingConfirmTimeoutMs]() {
        cancel(QString::fromUtf8("确认登录超时（%1 秒），已自动取消，继续监视直播间…").arg(ms / 1000));
    });
    // 用户直接点右上角关闭也要走取消分支，不能留下「没人管」的状态。
    // 注意这里必须延后一拍：QMessageBox 点按钮时，内部会先 done() 发 finished、
    // 再轮到我们连在 clicked 上的槽；不延后的话「登录」会先被当成「关窗取消」吞掉。
    // 延后执行时 *settled 已经由「登录」置位，自然就是空操作。
    QObject::connect(mb, &QDialog::finished, this, [this, cancel](int) {
        // 带 context 的 singleShot：窗口先于这一拍被销毁时回调不会执行，
        // 不会拿着一份指向已析构 WindowMain 的 this 去 appendStatus。
        QTimer::singleShot(0, this, [cancel]() { cancel(QString::fromUtf8("已关闭确认框，继续监视直播间…")); });
    });
    QObject::connect(yesBtn, &QAbstractButton::clicked, this, [this, cancel, settled, mbGuard, timerGuard, b]() {
        if (*settled) return;
        *settled = true;
        if (timerGuard) timerGuard->stop();
        appendStatus("已确认登录，正在提交…");
        if (mbGuard) mbGuard->close();
        // continueLastLogin 里要发网络请求，放线程池；顺带兜异常 ——
        // 这里已经不是原来的 exec() 栈，异常逃出去会直接 std::terminate。
        QThreadPool::globalInstance()->start([this, b]() {
            try { if (b) t1.continueLastLogin(); else t2.continueLastLogin(); }
            catch (const std::exception& e) { APPLOG_ERROR(std::string("continueLastLogin failed: ") + e.what()); appendStatus(QString::fromUtf8("登录提交失败：%1").arg(QString::fromUtf8(e.what()))); }
            catch (...) { APPLOG_ERROR("continueLastLogin unknown exception"); appendStatus("登录提交失败：未知错误"); }
            // 提交已结束（无论成败）：放开闸门，让下一张码能进来。
            // 不这么做的话，登录成功后闸门永远为 true，整轮静默到 25 秒看门狗。
            if (!b) t2.clearWaitingConfirm();
        });
    });

    timer->start();
    mb->show();
}

void WindowMain::onAutoScreen()
{
    // last_account 可能是 null（老配置或手改过的 json），(int) 强转在这里同样会抛 302，
    // 而这是用户勾选复选框就会走到的地方 —— 必须用 JsonInt 兜底。
    if (JsonInt(userinfo, "last_account", 0) == 0) { checkBoxAutoScreen->setChecked(false); QMessageBox::information(this, "提示", "你没有选择默认账号!", QMessageBox::Yes); return; }
    userinfo["auto_start"] = checkBoxAutoScreen->isChecked();
    m_config->updateConfig(userinfo.dump());
}

void WindowMain::onAutoExit()
{
    userinfo["auto_exit"] = checkBoxAutoExit->isChecked();
    m_config->updateConfig(userinfo.dump());
}

void WindowMain::onAutoLogin()
{
    userinfo["auto_login"] = checkBoxAutoLogin->isChecked();
    m_config->updateConfig(userinfo.dump());
}

void WindowMain::liveIdError(const LiveStreamStatus status)
{
    // 取流失败也只记日志框：用户重复点「监视」时不该被弹窗挡住。
    switch (status)
    {
    case LiveStreamStatus::Absent: appendStatus("直播间不存在，请检查房间号或链接"); break;
    case LiveStreamStatus::NotLive: appendStatus("直播间未开播"); break;
    case LiveStreamStatus::Error: appendStatus("直播间信息获取失败（网络或接口异常）"); break;
    default: break;
    }
}

int WindowMain::getSelectedRowIndex()
{
    QList<QTableWidgetItem*> items = tableWidget->selectedItems();
    return items.isEmpty() ? -1 : tableWidget->row(items.at(0));
}

bool WindowMain::checkDuplicates(const std::string uid)
{
    return findAccountRow(uid) >= 0;
}

int WindowMain::findAccountRow(const std::string& uid) const
{
    // 用 JsonAccountCount 而不是 userinfo["num"]：num 与 account.size() 不一致时
    // （删号失败过一次就会不一致）按 num 循环会越界读，按 num 取 uid 会抛 302。
    if (uid.empty()) return -1;
    const int total = JsonAccountCount(userinfo);
    for (int i = 0; i < total; i++)
        if (uid == JsonStr(userinfo["account"][i], "uid").toStdString()) return i;
    return -1;
}

bool WindowMain::GetStreamLink(LivePlatform platform, const std::string& roomid, std::string& url, std::map<std::string, std::string>& heards)
{
    APPLOG_INFO(std::string("GetStreamLink: platform=") +
                (platform == LivePlatform::BiliBili ? "BiliBili" : "Douyin") +
                " roomid=" + roomid);

    auto info = GetLiveInfo(platform, roomid);

    // 兜底：房间号是纯数字时无法自证平台，可能被送进了错误的接口
    // （典型症状：B 站对抖音 web_rid 返回 60004「直播间不存在」）。
    // 这里换平台再试一次，代价约 200~400ms，只在 Absent 时发生。
    if (info.status == LiveStreamStatus::Absent
        && std::all_of(roomid.begin(), roomid.end(),
                       [](unsigned char c) { return std::isdigit(c) != 0; }))
    {
        const LivePlatform other =
            (platform == LivePlatform::BiliBili) ? LivePlatform::Douyin : LivePlatform::BiliBili;
        APPLOG_INFO(std::string("GetStreamLink: Absent on ") +
                    (platform == LivePlatform::BiliBili ? "BiliBili" : "Douyin") +
                    ", retry on the other platform");
        auto retry = GetLiveInfo(other, roomid);
        if (retry.status == LiveStreamStatus::Normal)
        {
            APPLOG_INFO("GetStreamLink: retry succeeded, platform switched");
            info = retry;
            platform = other;
        }
    }

    {
        const char* st = "Normal";
        switch (info.status)
        {
        case LiveStreamStatus::Normal: st = "Normal"; break;
        case LiveStreamStatus::Absent: st = "Absent(直播间不存在)"; break;
        case LiveStreamStatus::NotLive: st = "NotLive(未开播)"; break;
        case LiveStreamStatus::Error: st = "Error(请求失败)"; break;
        default: st = "Unknown"; break;
        }
        APPLOG_INFO(std::string("GetStreamLink: GetLiveInfo status=") + st +
                    " linkLen=" + std::to_string(info.link.size()));
    }

    if (info.status == LiveStreamStatus::Normal)
    {
        url = info.link;
        // 记录 URL 特征，便于确认拿到的到底是不是有效流地址
        {
            const std::string& u = info.link;
            const auto qpos = u.find('?');
            APPLOG_INFO("GetStreamLink: url head=" + u.substr(0, qpos == std::string::npos ? 120 : qpos) +
                        "  hasQuery=" + (qpos != std::string::npos ? "1" : "0") +
                        "  totalLen=" + std::to_string(u.size()));
        }
        if (platform == LivePlatform::BiliBili)
        {
            heards["user_agent"] = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/126.0.0.0 Safari/537.36";
            heards["headers"] = "Referer: https://live.bilibili.com/\r\nOrigin: https://live.bilibili.com\r\n";
        }
        return true;
    }
    APPLOG_ERROR("GetStreamLink: aborted, status=" + std::to_string(static_cast<int>(info.status)));
    Q_EMIT LiveStreamLinkError(info.status);
    return false;
}

void WindowMain::SetWindowToFront() const
{
#ifdef _WIN32
    HWND hwnd = reinterpret_cast<HWND>(winId());
    if (GetForegroundWindow() == hwnd) return;
    ShowWindow(hwnd, SW_MINIMIZE);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE);
    SetForegroundWindow(hwnd);
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE);
#else
    if (windowHandle()) {
        windowHandle()->raise();
        windowHandle()->requestActivate();
    }
#endif
}

void WindowMain::failure()
{
    QMessageBox* mb = new QMessageBox(this);
    mb->setAttribute(Qt::WA_DeleteOnClose);
    mb->setText("登录状态失效，\n请重新添加账号！");
    mb->setWindowTitle("提示");
    mb->setIcon(QMessageBox::Information);
    mb->show();
}

void WindowMain::getInfo(int x, int)
{
    QTableWidgetItem* item = tableWidget->item(x, 2);
    if (!item) return;
    lineEditUname->setText(item->text());
    countA = x;
}

void WindowMain::SetDefaultAccount()
{
    int row = getSelectedRowIndex();
    if (row != -1) {
        userinfo["last_account"] = row + 1;
        m_config->updateConfig(userinfo.dump());
        QMessageBox::information(this, "设置成功！", "勾选下方\"启动时自动监视屏幕\"\n将在下次启动时自动扫描并使用该账号登录", QMessageBox::Yes);
    }
    else QMessageBox::information(this, "提示", "没有选择任何账号", QMessageBox::Yes);
}

void WindowMain::DeleteAccount()
{
    // 这个函数（右键菜单/槽调用）以前是拿 row 取名字、拿成员 countA 做 erase ——
    // 两个下标根本不是一回事：countA 是「上一次点过的行」，可以为 -1，
    // 也可以是用户先在别处点过一行留下的旧值。删错行、erase(-1) 崩掉都从这里来。
    // 现在统一只用 row：表格的行号就是账号数组的下标。
    const int row = getSelectedRowIndex();
    if (row == -1) { QMessageBox::information(this, "提示", "没有选择任何账号", QMessageBox::Yes); return; }

    try
    {
        if (!userinfo.is_object() || !userinfo.contains("account") || !userinfo["account"].is_array())
        {
            QMessageBox::warning(this, "删除失败", "账号列表读取异常，请检查配置文件", QMessageBox::Yes);
            return;
        }
        if (row < 0 || row >= static_cast<int>(userinfo["account"].size()))
        {
            QMessageBox::warning(this, "删除失败", "账号列表与界面不同步，请重新打开删除页", QMessageBox::Yes);
            return;
        }

        const QString name = JsonStr(userinfo["account"][row], "name");
        if (QMessageBox::information(this, "删除确认", QString("你正在删除账号\n%1").arg(name), QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) return;

        const int num = JsonAccountCount(userinfo);
        const int lastAccount = JsonInt(userinfo, "last_account");
        userinfo["num"] = std::max(0, num - 1);
        if (lastAccount == row + 1) userinfo["last_account"] = 0;
        else if (lastAccount > row + 1) userinfo["last_account"] = lastAccount - 1;
        userinfo["account"].erase(row);
        userinfo["num"] = static_cast<int>(userinfo["account"].size());
        m_config->updateConfig(userinfo.dump());
        if (row < tableWidget->rowCount()) tableWidget->removeRow(row);
        lineEditUname->setText("未选中");

        // countA 必须跟着索引一起搬家，不能一律置 -1：
        // 删掉的是别的行时，用户当前选中的账号还在，置 -1 会让「点监视」直接报未选择账号。
        if (countA == row) countA = -1;
        else if (countA > row) --countA;

        disconnect(tableWidget, &QTableWidget::itemChanged, this, &WindowMain::updateNote);
        const int remain = JsonAccountCount(userinfo);
        for (int i = 0; i < remain; i++)
            tableWidget->setItem(i, 0, new QTableWidgetItem(QString("%1").arg(i + 1)));
        connect(tableWidget, &QTableWidget::itemChanged, this, &WindowMain::updateNote);
    }
    catch (const std::exception& e)
    {
        APPLOG_ERROR(std::string("delete account failed: ") + e.what());
        QMessageBox::warning(this, "删除失败", QString::fromUtf8("删除账号时出错：%1").arg(QString::fromUtf8(e.what())));
        return;
    }
    catch (...)
    {
        APPLOG_ERROR("delete account failed: unknown exception");
        QMessageBox::warning(this, "删除失败", QString::fromUtf8("删除账号时出错：未知错误"));
        return;
    }
}

void WindowMain::pBtStop()
{
    const bool wasLive = t2.isRunning();
    const bool wasScreen = t1.isRunning();
    t1.stop();
    t2.stop();
    btnStartScreen->setText("监视屏幕");
    btnStartStream->setText("监视直播间");
    btnStartScreen->setChecked(false);
    btnStartStream->setChecked(false);
    btnStartScreen->setEnabled(true);
    btnStartStream->setEnabled(true);
    if (wasScreen) appendStatus("已停止监视屏幕");
    if (wasLive) appendStatus("已断开直播流");
}

void WindowMain::configInitUpdate()
{
    tableWidget->blockSignals(true);
    try
    {
        userinfo = nlohmann::json::parse(m_config->getConfig(), nullptr, false);
        if (userinfo.is_discarded())
            throw std::runtime_error("config json parse failed");
        // 这里是启动时唯一一次「全量读账号」：用户 json 里任意一个字段为 null
        // 都会让旧的裸取在启动瞬间就抛 302，然后被下面的 catch 当成「配置文件损坏」
        // 引导用户去重置 —— 而文件其实好好的。统一走 JsonStr 之后不再有这个问题。
        const int total = JsonAccountCount(userinfo);
        for (int i = 0; i < total; i++)
        {
            const nlohmann::json& acc = JsonAccountAt(userinfo, i);
            insertTableItems(JsonStr(acc, "uid"), JsonStr(acc, "name"), JsonStr(acc, "type"), JsonStr(acc, "note"));
        }
        if (total > 0 && countA == -1)
        {
            // last_account 是 1-based，且可能是 null / 大于账号数（手改配置或删号失败过）。
            // 直接拿来当数组下标会越界，所以钳到 [0, total-1]。
            const int last = JsonInt(userinfo, "last_account", 0);
            countA = std::min(std::max(last - 1, 0), total - 1);
            lineEditUname->setText(JsonStr(JsonAccountAt(userinfo, countA), "name"));
            tableWidget->setCurrentCell(countA, 0);
        }
        const int lastAccount = JsonInt(userinfo, "last_account", 0);
        if (JsonInt(userinfo, "auto_start", 0) != 0 && lastAccount != 0 && total > 0)
        {
            countA = std::min(std::max(lastAccount - 1, 0), total - 1);
            btnStartScreen->clicked(true);
            btnStartScreen->setChecked(true);
            checkBoxAutoScreen->setChecked(true);
            lineEditUname->setText(JsonStr(JsonAccountAt(userinfo, countA), "name"));
            tableWidget->setCurrentCell(countA, QItemSelectionModel::Select);
        }
        if (JsonInt(userinfo, "auto_exit", 0) != 0) checkBoxAutoExit->setChecked(true);
        if (JsonInt(userinfo, "auto_login", 0) != 0) checkBoxAutoLogin->setChecked(true);
        refreshLiveRoomIds();
        startAccountSelfCheck();
    }
    catch (const std::exception& e)
    {
        APPLOG_ERROR(std::string("configInitUpdate exception: ") + e.what());
        if (QMessageBox::information(this, "错误", "配置文件错误！\n重置配置文件为空？", QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes)
            m_config->defaultConfig();
        else { QMessageBox::information(this, "错误", "配置文件错误！\n无法继续运行！", QMessageBox::Yes); exit(1); }
    }
    tableWidget->blockSignals(false);
}

void WindowMain::updateNote(QTableWidgetItem* item)
{
    if (!item || item->column() != 5) return;
    QString text = item->text();
    const int row = item->row();
    // 表格行号理论上不会超过账号数，但删号中途刷新过就会有这种瞬间；
    // 越界写 note 会往不存在的元素上挂字段，配着一堆 null 更容易在下一次读取时炸。
    if (!userinfo.is_object() || !userinfo.contains("account") || !userinfo["account"].is_array()) return;
    if (row < 0 || row >= static_cast<int>(userinfo["account"].size())) return;
    userinfo["account"][row]["note"] = text.toStdString();
    m_config->updateConfig(userinfo.dump());
}

void WindowMain::appendStatus(const QString& text)
{
    if (statusLog == nullptr) return;
    if (QThread::currentThread() != statusLog->thread())
    {
        // 取流 / 解码都在工作线程，直接 setPlainText 会跨线程碰控件。
        QMetaObject::invokeMethod(statusLog, [self = QPointer<WindowMain>(this), text] {
            if (self) self->appendStatus(text);
        }, Qt::QueuedConnection);
        return;
    }
    const QString stamp = QTime::currentTime().toString("HH:mm:ss");
    statusLog->append(QStringLiteral("<span style='color:#B8B0A2'>%1</span>&nbsp;&nbsp;%2")
                          .arg(stamp, text.toHtmlEscaped()));
    // 只留最近 200 行，长时间挂机不至于把内存吃掉
    if (statusLog->document()->blockCount() > 200)
    {
        QTextCursor c(statusLog->document());
        c.movePosition(QTextCursor::Start);
        c.select(QTextCursor::BlockUnderCursor);
        c.removeSelectedText();
        c.deleteChar();
    }
    QScrollBar* sb = statusLog->verticalScrollBar();
    sb->setValue(sb->maximum());
}

void WindowMain::copyEntireRow(int row)
{
    // 隐式转换 std::string stoken = userinfo["account"][row]["access_key"] 本质就是
    // get<std::string>()，字段是 null 一样抛 302 —— 复制 Cookie 这个右键菜单项
    // 之前也是能直接崩的入口，一并换成 JsonStr。
    if (!userinfo.is_object() || !userinfo.contains("account") || !userinfo["account"].is_array()) return;
    if (row < 0 || row >= static_cast<int>(userinfo["account"].size())) return;
    const nlohmann::json& acc = userinfo["account"][row];
    const std::string stoken = JsonStr(acc, "access_key").toStdString();
    const std::string stuid = JsonStr(acc, "uid").toStdString();
    const std::string mid = JsonStr(acc, "mid").toStdString();
    // 比较留在 std::string 侧：和上面三个字段同一口径，也不依赖 QString 的隐式 ASCII 转换。
    if (JsonStr(acc, "type").toStdString() == "崩坏3B服") { QMessageBox::information(this, "提示", "暂时不支持B服Cookie", QMessageBox::Yes); return; }
    QApplication::clipboard()->setText(QString::fromStdString("stoken=" + stoken + "; stuid=" + stuid + "; mid=" + mid));
}

void OnlineUpdate::run()
{
    try
    {
        auto str = getOAString();
        APPLOG_INFO("OnlineUpdate done, len=" + std::to_string(str.size()));
    }
    catch (const std::exception& e)
    {
        APPLOG_ERROR(std::string("OnlineUpdate exception: ") + e.what());
    }
    catch (...)
    {
        APPLOG_ERROR("OnlineUpdate unknown exception");
    }
}
OnlineUpdate::~OnlineUpdate() { wait(); }
void configInitLoad::run()
{
    try { Q_EMIT userinfoTrue(); }
    catch (const std::exception& e) { APPLOG_ERROR(std::string("configInitLoad exception: ") + e.what()); }
    catch (...) { APPLOG_ERROR("configInitLoad unknown exception"); }
}
configInitLoad::~configInitLoad() { wait(); }