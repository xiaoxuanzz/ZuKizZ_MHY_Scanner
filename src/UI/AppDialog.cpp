#include "AppDialog.h"

#include <QApplication>
#include <QEventLoop>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QVBoxLayout>

namespace
{

// 圆形渐变图标 + 白色符号。warn=false 画对勾，true 画叹号。
QPixmap MakeGlyph(bool warn)
{
    const int G = 56;
    QPixmap pm(G * 2, G * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    QLinearGradient g(0, 0, 0, G);
    if (warn) { g.setColorAt(0.0, QColor("#f59e0b")); g.setColorAt(1.0, QColor("#d97706")); }
    else      { g.setColorAt(0.0, QColor("#3b82f6")); g.setColorAt(1.0, QColor("#1d4ed8")); }
    p.setBrush(g);
    p.setPen(Qt::NoPen);
    p.drawEllipse(QRectF(0, 0, G, G));
    p.setPen(QPen(QColor("#ffffff"), 4.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (!warn)
    {
        QPainterPath path;
        path.moveTo(G * 0.30, G * 0.52);
        path.lineTo(G * 0.44, G * 0.66);
        path.lineTo(G * 0.72, G * 0.36);
        p.drawPath(path);
    }
    else
    {
        p.drawLine(QPointF(G * 0.5, G * 0.27), QPointF(G * 0.5, G * 0.60));
        p.drawPoint(QPointF(G * 0.5, G * 0.72));
    }
    p.end();
    return pm;
}

// 覆盖在宿主控件上的模态卡片。
//
// 不用 QDialog：QDialog 哪怕设成 Qt::Widget 也会走 exec() 的嵌套事件循环，
// 而 Android 上那个循环里触摸事件的跨窗口重映射会失效，按钮点了没反应。
// 这里改成纯子控件 + 显式 QEventLoop，事件全部在同一个窗口内派发。
class Sheet : public QWidget
{
public:
    Sheet(QWidget* host, const QString& title, const QString& text, bool warn,
          const QString& okText, const QString& cancelText)
        : QWidget(host), m_host(host)
    {
        setObjectName("appDialogSheet");
        setAttribute(Qt::WA_StyledBackground, true);
        setAutoFillBackground(true);
        {
            QPalette mp = palette();
            mp.setColor(QPalette::Window, QColor(15, 23, 42, 140));
            setPalette(mp);
        }
        // 自己吃掉所有输入，绝不穿透到下面的页面
        setAttribute(Qt::WA_NoMousePropagation, true);

        QVBoxLayout* outer = new QVBoxLayout(this);
        outer->setContentsMargins(30, 0, 30, 0);
        outer->addStretch(1);

        QFrame* card = new QFrame(this);
        card->setObjectName("adCard");
        card->setStyleSheet(
            "QFrame#adCard{background:#ffffff;border:none;border-radius:20px;}");
        QVBoxLayout* cl = new QVBoxLayout(card);
        cl->setContentsMargins(24, 24, 24, 18);
        cl->setSpacing(0);

        QLabel* glyph = new QLabel(card);
        glyph->setPixmap(MakeGlyph(warn));
        glyph->setFixedSize(56, 56);
        glyph->setAlignment(Qt::AlignCenter);
        cl->addWidget(glyph, 0, Qt::AlignHCenter);
        cl->addSpacing(14);

        if (!title.isEmpty())
        {
            QLabel* t = new QLabel(title, card);
            t->setAlignment(Qt::AlignCenter);
            t->setWordWrap(true);
            t->setTextInteractionFlags(Qt::NoTextInteraction);
            t->setStyleSheet(
                "font-size:18px;font-weight:bold;color:#0f172a;background:transparent;");
            cl->addWidget(t);
            cl->addSpacing(10);
        }

        QLabel* body = new QLabel(text, card);
        body->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
        body->setWordWrap(true);
        body->setTextInteractionFlags(Qt::NoTextInteraction);
        body->setStyleSheet(warn
            ? "font-size:14px;color:#b45309;background:transparent;"
            : "font-size:14px;color:#475569;background:transparent;");
        cl->addWidget(body);
        cl->addSpacing(20);

        QHBoxLayout* btns = new QHBoxLayout();
        btns->setSpacing(10);

        if (!cancelText.isEmpty())
        {
            QPushButton* cancel = new QPushButton(cancelText, card);
            cancel->setCursor(Qt::PointingHandCursor);
            cancel->setFixedHeight(48);
            cancel->setStyleSheet(
                "QPushButton{background:#f1f5f9;color:#475569;border:1px solid #e2e8f0;"
                "border-radius:13px;font-size:15px;}"
                "QPushButton:pressed{background:#e2e8f0;}");
            QObject::connect(cancel, &QPushButton::clicked, this, [this]() { finish(false); });
            btns->addWidget(cancel, 1);
        }

        QPushButton* ok = new QPushButton(okText, card);
        ok->setCursor(Qt::PointingHandCursor);
        ok->setFixedHeight(48);
        ok->setStyleSheet(
            "QPushButton{background:#2563eb;color:#ffffff;border:none;border-radius:13px;"
            "font-size:15px;font-weight:bold;}"
            "QPushButton:pressed{background:#1e40af;}");
        QObject::connect(ok, &QPushButton::clicked, this, [this]() { finish(true); });
        btns->addWidget(ok, 1);

        cl->addLayout(btns);
        outer->addWidget(card);
        outer->addStretch(1);
    }

    // 阻塞直到用户选择。返回 true = 点了确认。
    bool run()
    {
        QPointer<QWidget> guard(m_host);
        setGeometry(m_host->rect());
        // 小窗适配：卡片宽度不能超过窗口，否则按钮会被裁到屏幖外
        if (QFrame* f = findChild<QFrame*>(QStringLiteral("adCard")))
        {
            const int avail = qMax(180, m_host->width() - 32);
            f->setMaximumWidth(qMin(400, avail));
        }
        raise();
        show();

        QEventLoop loop;
        m_loop = &loop;
        loop.exec();
        m_loop = nullptr;

        if (m_host) m_host->removeEventFilter(this);
        deleteLater();
        return m_result;
    }

protected:
    void resizeEvent(QResizeEvent* e) override
    {
        QWidget::resizeEvent(e);
        if (m_host) setGeometry(m_host->rect());
    }

private:
    void finish(bool ok)
    {
        m_result = ok;
        if (m_loop) m_loop->quit();
    }

    QWidget* m_host = nullptr;
    QEventLoop* m_loop = nullptr;
    bool m_result = false;
};

#ifdef __ANDROID__
int RunSheet(QWidget* parent, const QString& title, const QString& text, bool warn,
             bool ask, const QString& okText, const QString& cancelText)
{
    if (!parent) parent = QApplication::activeWindow();
    if (!parent) return ask ? 0 : QMessageBox::Ok;

    Sheet* sheet = new Sheet(parent, title, text, warn,
                             okText.isEmpty() ? QString::fromUtf8("\u77e5\u9053\u4e86") : okText,
                             ask ? (cancelText.isEmpty() ? QString::fromUtf8("\u53d6\u6d88")
                                                         : cancelText)
                                 : QString());
    const bool ok = sheet->run();
    return ask ? (ok ? 1 : 0) : QMessageBox::Ok;
}
#endif

} // namespace

namespace AppDialog
{

int Info(QWidget* parent, const QString& title, const QString& text)
{
#ifdef __ANDROID__
    return RunSheet(parent, title, text, false, false, QString(), QString());
#else
    return QMessageBox::information(parent, title, text, QMessageBox::Yes);
#endif
}

bool Confirm(QWidget* parent, const QString& title, const QString& text,
             const QString& okText, const QString& cancelText)
{
#ifdef __ANDROID__
    return RunSheet(parent, title, text, false, true, okText, cancelText) == 1;
#else
    return QMessageBox::information(parent, title, text,
                                    QMessageBox::Yes, QMessageBox::No) == QMessageBox::Yes;
#endif
}

int Warn(QWidget* parent, const QString& title, const QString& text)
{
#ifdef __ANDROID__
    return RunSheet(parent, title, text, true, false, QString(), QString());
#else
    return QMessageBox::warning(parent, title, text, QMessageBox::Yes);
#endif
}

} // namespace AppDialog
