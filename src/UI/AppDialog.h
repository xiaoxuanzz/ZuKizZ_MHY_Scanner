#pragma once

#include <QDialog>
#include <QMessageBox>
#include <QString>

// 安卓上 QMessageBox 是独立顶层窗口，Qt 的触摸事件经常投递不到它的按钮上
// （表现就是「弹窗能看见、点确定/取消没反应」）。这个项目里 QMessageBox
// 用了三十多处，逐个改不现实，所以在这里统一兜住。
//
// 实现要点：安卓分支用「父窗口内的子控件 + 自绘卡片」，不用独立窗口，
// 也不用嵌套事件循环。点击判定靠父控件的事件过滤器，不依赖 Qt 的
// 跨窗口派发，从根本上避开了坐标错位。
namespace AppDialog
{
// 只有一个确认按钮
int Info(QWidget* parent, const QString& title, const QString& text);

// 有确认 / 取消两个按钮，返回 true 表示确认
bool Confirm(QWidget* parent, const QString& title, const QString& text,
             const QString& okText = QString(),
             const QString& cancelText = QString());

// 警告样式（橙色图标 + 橙色文字）
int Warn(QWidget* parent, const QString& title, const QString& text);
}
