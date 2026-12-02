#pragma once
//
// Theme.hpp —— 界面配色与样式集中定义
//
// 配色方向：暖调大地色（避开蓝紫）
//   * 侧边栏：深墨绿渐变，稳重压场
//   * 内容区：暖米白斜向渐变，不刺眼
//   * 主强调：陶土橘（terracotta），温润有质感
//   * 次强调：鼠尾草绿（sage），自然不跳
//   * 提示：暖沙金
//
// 换配色只改这里的色值即可，不影响业务代码。
//

#include <QString>

namespace theme
{
// ————————————————— 基础色板 —————————————————
inline const char* BgTop       = "#FDFCFA";   // 内容区渐变起点（暖白）
inline const char* BgMid       = "#F7F4EE";
inline const char* BgBottom    = "#EFEAE0";   // 更暖的米色，拉开层次
inline const char* Surface     = "#FFFFFF";
inline const char* SurfaceAlt  = "#FCFAF6";   // 斑马纹（暖）
inline const char* Border      = "#E4DED3";   // 描边（暖灰）
inline const char* BorderSoft  = "#EFEAE2";
inline const char* Text        = "#2A2724";   // 主文字（暖近黑）
inline const char* TextMuted   = "#726B60";
inline const char* TextFaint   = "#A79F92";

// 侧边栏：深墨绿（提高一点绿意，避免发灰）
inline const char* SideTop     = "#213129";
inline const char* SideMid     = "#17241D";
inline const char* SideBottom  = "#0C1511";
inline const char* SideText    = "#94A69C";
inline const char* SideHover   = "#26382E";
inline const char* SideLine    = "#2F4539";

// 强调色（提高饱和度，去灰）
inline const char* Clay       = "#C46B3F";    // 陶土橘（更饱和）
inline const char* ClayLite   = "#DF8A57";
inline const char* Sage       = "#5E9270";    // 鼠尾草绿（更饱和）
inline const char* SageLite   = "#84BC95";
inline const char* Sand       = "#CE9130";    // 暖沙金
inline const char* SandLite   = "#EDBE62";
inline const char* Rust       = "#B8503C";    // 赤陶红
inline const char* RustLite   = "#D4796A";
inline const char* InkGreen   = "#2F6350";    // 深绿（强调文字）

inline QString Hex(const char* c) { return QString::fromLatin1(c); }

// ————————————————— 组件样式 —————————————————

// 侧边栏：三停深墨绿渐变
inline QString Sidebar()
{
    return QStringLiteral(
        "QWidget#sidebar{"
        "  background: qlineargradient(x1:0, y1:0, x2:0.55, y2:1,"
        "    stop:0 %1, stop:0.45 %2, stop:1 %3);"
        "}").arg(Hex(SideTop), Hex(SideMid), Hex(SideBottom));
}

// 侧边栏导航：选中时左侧陶土色竖条 + 向右淡出高光
inline QString SideButton()
{
    return QStringLiteral(
        "QPushButton{"
        "  color:%1; background:transparent; border:none;"
        "  border-left:3px solid transparent;"
        "  text-align:center; padding:12px 0;"
        "  font-size:13px; font-family:'Microsoft YaHei';"
        "  outline:none;"
        "}"
        "QPushButton:focus{ outline:none; border:none;"
        "  border-left:3px solid transparent; }"
        "QPushButton:hover{"
        "  color:#FFFFFF;"
        "  background:qlineargradient(x1:0,y1:0,x2:1,y2:0,"
        "    stop:0 %2, stop:1 transparent);"
        "  border-left:3px solid %3;"
        "}"
        "QPushButton:checked{"
        "  color:#FFFFFF;"
        "  background:qlineargradient(x1:0,y1:0,x2:1,y2:0,"
        "    stop:0 %4, stop:1 transparent);"
        "  border-left:3px solid %3; font-weight:600;"
        "}")
        .arg(Hex(SideText), Hex(SideHover), Hex(Clay),
             QStringLiteral("#2C4038"));
}

// 内容区：暖白 → 浅驼色的斜向渐变，拉开与白卡的层次
inline QString ContentArea()
{
    return QStringLiteral(
        "QStackedWidget{"
        "  background: qlineargradient(x1:0, y1:0, x2:0.6, y2:1,"
        "    stop:0 #FFFDFA, stop:0.45 #F8F3EA, stop:1 #EDE4D6);"
        "}");
}

// 表格：暖色表头 + 斑马纹 + 陶土浅底选中
inline QString Table()
{
    return QStringLiteral(
        "QTableWidget{"
        "  background:%1; border:1px solid %2; border-radius:10px;"
        "  gridline-color:transparent; font-size:13px;"
        "  font-family:'Microsoft YaHei'; color:%3;"
        "  selection-background-color:#F7E9DE; selection-color:%3;"
        "  alternate-background-color:%4; outline:none;"
        "  padding:0px;"
        "}"
        "QTableWidget::item{"
        "  border:none; border-bottom:1px solid %5; padding:0px 10px;"
        "}"
        "QTableWidget::item:selected{"
        "  background:qlineargradient(x1:0,y1:0,x2:1,y2:0,"
        "    stop:0 #F8EBE1, stop:1 #FCF5EC);"
        "  color:%3;"
        "}"
        "QTableWidget::item:hover{ background:#FCF8F2; }"
        "QTableCornerButton::section{"
        "  background:%1; border:none;"
        "}"
        "QHeaderView{ background:%1; border:none; }"
        "QHeaderView::section{"
        "  background:qlineargradient(x1:0,y1:0,x2:0,y2:1,"
        "    stop:0 #FAF6EF, stop:1 #F1EBE0);"
        "  color:#7A7165; border:none;"
        "  border-bottom:1px solid %2; border-right:1px solid %5;"
        "  padding:0px 10px; font-weight:600; font-size:12px;"
        "  letter-spacing:0.8px; height:34px;"
        "  font-family:'Microsoft YaHei';"
        "}"
        "QHeaderView::section:first{ border-top-left-radius:9px; }"
        "QHeaderView::section:last{ border-right:none; border-top-right-radius:9px; }"
        "QScrollBar:vertical{ background:transparent; width:10px; margin:3px 2px; }"
        "QScrollBar::handle:vertical{"
        "  background:qlineargradient(x1:0,y1:0,x2:1,y2:0,"
        "    stop:0 #D8CDBC, stop:1 #E6DCCD);"
        "  border-radius:4px; min-height:28px;"
        "}"
        "QScrollBar::handle:vertical:hover{ background:#C6B9A5; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical{ height:0; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical{ background:transparent; }")
        .arg(Hex(Surface), Hex(Border), Hex(Text), Hex(SurfaceAlt),
             Hex(BorderSoft));
}

// 操作区卡片
inline QString Card()
{
    return QStringLiteral(
        "QFrame{"
        "  background:qlineargradient(x1:0,y1:0,x2:0,y2:1,"
        "    stop:0 #FFFFFF, stop:1 #FDFCFA);"
        "  border:1px solid %1; border-radius:10px;"
        "}").arg(Hex(Border));
}

// 输入框
inline QString LineEdit()
{
    return QStringLiteral(
        "QLineEdit{"
        "  padding:6px 9px; border:1px solid %1; border-radius:7px;"
        "  background:%2; color:%3; font-size:12px;"
        "  selection-background-color:#E9D9CC;"
        "}"
        "QLineEdit:focus{ border:1px solid %4; background:#FFFFFF; }")
        .arg(Hex(Border), QStringLiteral("#FCFBF9"), Hex(Text), Hex(Clay));
}

// 下拉框
inline QString ComboBox()
{
    return QStringLiteral(
        "QComboBox{"
        "  padding:6px 9px; border:1px solid %1; border-radius:7px;"
        "  background:%2; color:%3; font-size:12px;"
        "}"
        "QComboBox:hover{ border:1px solid #DCC3B2; }"
        "QComboBox:focus{ border:1px solid %4; background:#FFFFFF; }"
        "QComboBox::drop-down{ border:none; width:20px; }"
        "QComboBox QAbstractItemView{"
        "  border:1px solid %1; border-radius:7px; background:#FFFFFF;"
        "  selection-background-color:#F6EDE6; selection-color:%3;"
        "  outline:none; padding:4px;"
        "}")
        .arg(Hex(Border), QStringLiteral("#FCFBF9"), Hex(Text), Hex(Clay));
}

// 主按钮：陶土橘渐变
inline QString ButtonPrimary()
{
    return QStringLiteral(
        "QPushButton{"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "    stop:0 %1, stop:1 %2);"
        "  color:#FFFFFF; border:none; border-radius:7px;"
        "  padding:7px 18px; font-size:12px; font-weight:600;"
        "}"
        "QPushButton:hover{"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "    stop:0 %3, stop:1 #E39B77);"
        "}"
        "QPushButton:pressed{ background:#A85F3D; }"
        "QPushButton:disabled{ background:#D8D2C8; color:#FFFFFF; }")
        .arg(Hex(Clay), Hex(ClayLite), QStringLiteral("#CE7E58"));
}

// 监视屏幕：鼠尾草绿
inline QString ButtonMint()
{
    return QStringLiteral(
        "QPushButton{"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "    stop:0 %1, stop:1 %2);"
        "  color:#FFFFFF; border:none; border-radius:8px;"
        "  font-size:13px; font-weight:600; letter-spacing:0.5px;"
        "}"
        "QPushButton:hover{"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "    stop:0 #7CA989, stop:1 #9FC8AB);"
        "}"
        "QPushButton:pressed{ background:#5D876C; }"
        "QPushButton:checked{ background:#5D876C; }"
        "QPushButton:disabled{ background:#DCD8D0; color:#A9A398; }")
        .arg(Hex(Sage), Hex(SageLite));
}

// 监视直播间：暖沙金
inline QString ButtonAmber()
{
    return QStringLiteral(
        "QPushButton{"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "    stop:0 %1, stop:1 %2);"
        "  color:#FFFFFF; border:none; border-radius:8px;"
        "  font-size:13px; font-weight:600; letter-spacing:0.5px;"
        "}"
        "QPushButton:hover{"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "    stop:0 #DBA750, stop:1 #F0CB87);"
        "}"
        "QPushButton:pressed{ background:#B9853A; }"
        "QPushButton:checked{ background:#B9853A; }"
        "QPushButton:disabled{ background:#DCD8D0; color:#A9A398; }")
        .arg(Hex(Sand), Hex(SandLite));
}

// 危险按钮
inline QString ButtonDanger()
{
    return QStringLiteral(
        "QPushButton{"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "    stop:0 %1, stop:1 %2);"
        "  color:#FFFFFF; border:none; border-radius:8px;"
        "  padding:10px 30px; font-size:13px; font-weight:600;"
        "}"
        "QPushButton:hover{ background:#AA5142; }")
        .arg(Hex(Rust), Hex(RustLite));
}

// 复选框
// 注意：自定义 indicator 后必须显式给出勾选态样式，否则选了看不出来。
// 这里不用图片资源（避免 QtSvg 依赖）：勾选后显示一个白点 + 实心底色，
// 配合在窗口里绘制的小对勾控件一起使用。
inline QString CheckBox()
{
    return QStringLiteral(
        "QCheckBox{"
        "  font-size:12px; color:%1; spacing:8px;"
        "  padding:2px 0;"
        "}"
        "QCheckBox::indicator{"
        "  width:15px; height:15px; border-radius:4px;"
        "  border:1.5px solid #CFC8BC; background:#FFFFFF;"
        "}"
        "QCheckBox::indicator:hover{ border:1.5px solid %2; }"
        "QCheckBox::indicator:checked{"
        "  border:1.5px solid %3;"
        "  background:%3;"
        "  image:none;"
        "}"
        "QCheckBox::indicator:checked:hover{ background:%4; border:1.5px solid %4; }"
        "QCheckBox::indicator:disabled{ border:1.5px solid #E0DBD2; background:#F5F2EC; }"
        "QCheckBox:checked{ color:%1; font-weight:600; }")
        .arg(Hex(Text), Hex(ClayLite), Hex(Clay), QStringLiteral("#CE7E58"));
}

// 表单标签
inline QString FieldLabel()
{
    return QStringLiteral("QLabel{ font-size:12px; color:%1; }").arg(Hex(TextMuted));
}

// 公告条：暖米底 + 沙金描边
inline QString NoticeBar()
{
    return QStringLiteral(
        "QLabel{"
        "  background:qlineargradient(x1:0,y1:0,x2:1,y2:0,"
        "    stop:0 #FBF3E6, stop:1 #FDF8F0);"
        "  border:1px solid #EEDFC6; border-radius:7px;"
        "  color:#8A6A38; font-size:11px; padding:0 10px;"
        "}");
}

// 关于页
inline QString AboutTitle()
{
    return QStringLiteral("font-size:25px; font-weight:700; color:%1; letter-spacing:1px;")
        .arg(Hex(Text));
}

inline QString AboutSub()
{
    return QStringLiteral("font-size:13px; color:%1;").arg(Hex(TextMuted));
}

inline QString AboutFaint()
{
    return QStringLiteral("font-size:12px; color:%1;").arg(Hex(TextFaint));
}

inline QString Link()
{
    return QStringLiteral("font-size:12px; color:%1;").arg(Hex(InkGreen));
}

inline QString VersionLabel()
{
    return QStringLiteral(
        "color:#5F6F66; font-size:10px; padding:10px 0;"
        "font-family:'Microsoft YaHei'; letter-spacing:0.5px;");
}

// 侧边栏分隔线（中间亮、两端淡出）
inline QString SideDivider()
{
    return QStringLiteral(
        "background:qlineargradient(x1:0,y1:0,x2:1,y2:0,"
        "  stop:0 transparent, stop:0.5 %1, stop:1 transparent);")
        .arg(Hex(SideLine));
}

// 品牌图标块渐变
inline QString BrandMark()
{
    return QStringLiteral(
        "QLabel{"
        "  background: qlineargradient(x1:0,y1:0,x2:1,y2:1,"
        "    stop:0 %1, stop:1 %2);"
        "  color:#FFFFFF; font-size:15px; font-weight:700;"
        "  border-radius:9px;"
        "}").arg(Hex(Clay), Hex(SandLite));
}
}
