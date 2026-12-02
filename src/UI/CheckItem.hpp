#pragma once
//
// CheckItem.hpp —— 轻量自定义复选框
//
// 为什么不用 QCheckBox：
//   QSS 自定义 ::indicator 之后，勾选态必须靠图片资源渲染；
//   项目没有引入 QtSvg 模块，用 image:url() 会静默失效，
//   结果是「勾上了但看不到勾」。这里改为自绘，任何环境下都清晰可见。
//

#include <QAbstractButton>
#include <QPainter>
#include <QPainterPath>

class CheckItem : public QAbstractButton
{
public:
    explicit CheckItem(const QString& text, QWidget* parent = nullptr)
        : QAbstractButton(parent)
    {
        setText(text);
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        m_font = font();
        m_font.setFamily("Microsoft YaHei");
        m_font.setPixelSize(12);
        setFont(m_font);
        setMinimumHeight(22);
    }

    void setAccent(const QColor& c) { m_accent = c; update(); }
    QSize sizeHint() const override
    {
        const QFontMetrics fm(m_font);
        return QSize(kBox + kGap + fm.horizontalAdvance(text()) + 4, 22);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);

        const int boxTop = (height() - kBox) / 2;
        const QRectF box(1.0, boxTop, kBox, kBox);

        const bool on = isChecked();
        const bool hover = underMouse();

        // 框体
        QColor border = on ? m_accent : QColor("#CFC8BC");
        if (!on && hover)
        {
            border = m_accent.lighter(115);
        }
        p.setPen(QPen(border, 1.5));
        p.setBrush(on ? m_accent : QColor("#FFFFFF"));
        p.drawRoundedRect(box, 4.0, 4.0);

        // 勾
        if (on)
        {
            QPen tick(QColor("#FFFFFF"), 1.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(tick);
            QPainterPath path;
            const QPointF a(box.left() + 3.6, box.top() + 7.6);
            const QPointF b(box.left() + 6.4, box.top() + 10.4);
            const QPointF c(box.left() + 11.2, box.top() + 4.6);
            path.moveTo(a);
            path.lineTo(b);
            path.lineTo(c);
            p.drawPath(path);
        }

        // 文本
        p.setPen(on ? QColor("#26251F") : QColor("#4A463F"));
        QFont f = m_font;
        f.setBold(on);
        p.setFont(f);
        const QRect textRect(kBox + kGap, 0, width() - kBox - kGap, height());
        p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, text());
    }

private:
    static constexpr int kBox = 15;
    static constexpr int kGap = 8;
    QColor m_accent{ 0xC2, 0x70, 0x4A };   // 陶土橘
    QFont m_font;
};
