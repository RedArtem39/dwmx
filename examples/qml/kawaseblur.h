// SPDX-License-Identifier: GPL-2.0-or-later
// KawaseBlur: a QML element that puts dwmx's Dual Kawase blur behind its whole window.
// Drop this file into a Qt 6 project, link dwmapi, user32 and gdi32, keep dwmx.dll next to the exe. dwmx.dll is loaded at run time,
// so the program also starts without it (then there is simply no blur: check `active`).
#pragma once
#include <QAbstractNativeEventFilter>
#include <QCoreApplication>
#include <QLibrary>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <QColor>
#include <QtQml/qqmlregistration.h>
#include <windows.h>
#include <dwmapi.h>
#include "dwmx.h"

class KawaseBlur : public QQuickItem, QAbstractNativeEventFilter {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(qreal radius MEMBER m_radius NOTIFY changed)           // px
    Q_PROPERTY(qreal saturation MEMBER m_saturation NOTIFY changed)   // 1 = unchanged
    Q_PROPERTY(QColor tint MEMBER m_tint NOTIFY changed)              // alpha = strength
    Q_PROPERTY(qreal luminosity MEMBER m_luminosity NOTIFY changed)   // 0..1
    Q_PROPERTY(qreal grain MEMBER m_grain NOTIFY changed)             // 0..1
    Q_PROPERTY(qreal corners MEMBER m_corners NOTIFY changed)         // window corner radius, < 0 = leave alone
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)          // dwmx accepted the blur
public:
    explicit KawaseBlur(QQuickItem* parent = nullptr) : QQuickItem(parent) {
        connect(this, &KawaseBlur::changed, this, &KawaseBlur::apply);
        connect(&m_poll, &QTimer::timeout, this, &KawaseBlur::apply);   // dwmx may start after the program
        m_poll.start(2000);
        qApp->installNativeEventFilter(this);
    }
    bool active() const { return m_active; }
signals:
    void changed();
    void activeChanged();
protected:
    void itemChange(ItemChange c, const ItemChangeData& d) override {
        QQuickItem::itemChange(c, d);
        if (c != ItemSceneChange) return;
        if (m_window) disconnect(m_window, nullptr, this, nullptr);
        m_window = d.window;
        if (m_window) connect(m_window, &QWindow::visibleChanged, this, &KawaseBlur::apply);
        apply();
    }
private:
    // Windows paints framed windows white under the QML scene, which would cover the blur. GDI black has alpha 0.
    bool nativeEventFilter(const QByteArray&, void* message, qintptr* result) override {
        auto* m = static_cast<MSG*>(message);
        if (!m_hwnd || m->hwnd != m_hwnd || m->message != WM_ERASEBKGND) return false;
        RECT rc; GetClientRect(m_hwnd, &rc);
        FillRect(HDC(m->wParam), &rc, HBRUSH(GetStockObject(BLACK_BRUSH)));
        *result = 1;
        return true;
    }
    void apply() {
        if (!isComponentComplete() || !m_window || !m_window->isVisible()) return;
        HWND h = HWND(m_window->winId());   // visibleChanged comes before the native window exists: winId() creates it
        MARGINS m{ -1, -1, -1, -1 };   // backdrop under the whole window, not only the title bar
        if (h != m_hwnd) DwmExtendFrameIntoClientArea(h, &m);
        using Set = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        static auto set = Set(QLibrary::resolve("dwmx", "DwmxSetWindowAttribute"));
        bool ok = false;
        if (set) {
            DWMX_BACKDROP b{};
            b.kind = DWMXBD_GLASS;
            b.blurRadius = float(m_radius);
            b.saturation = float(m_saturation);
            b.tint = m_tint.rgba();
            b.luminosity = float(m_luminosity);
            b.grain = float(m_grain);
            ok = SUCCEEDED(set(h, DWMXWA_BACKDROP, &b, sizeof b));
            float r = float(m_corners);
            if (ok && r >= 0) set(h, DWMXWA_CORNER_RADIUS, &r, sizeof r);
        }
        // DWM only creates the backdrop layer for windows with a backdrop type; dwmx then draws its own material in it.
        // Set it only when dwmx took the window, so stock acrylic is never shown.
        int type = ok ? 3 : 1;   // DWMWA_SYSTEMBACKDROP_TYPE: acrylic layer / none
        if (h != m_hwnd || ok != m_active) DwmSetWindowAttribute(h, 38, &type, sizeof type);
        if (h != m_hwnd) {
            m_hwnd = h;
            RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ERASENOW);
        }
        if (ok != m_active) { m_active = ok; emit activeChanged(); }
    }
    void componentComplete() override { QQuickItem::componentComplete(); apply(); }

    QPointer<QQuickWindow> m_window;
    HWND m_hwnd = nullptr;
    QTimer m_poll;
    qreal m_radius = 90, m_saturation = 1, m_luminosity = 0, m_grain = 0, m_corners = -1;
    QColor m_tint = QColor(0, 0, 0, 0);
    bool m_active = false;
};
