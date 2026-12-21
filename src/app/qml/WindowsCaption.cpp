#include "WindowsCaption.h"

#include <QAbstractNativeEventFilter>
#include <QGuiApplication>
#include <QPointer>
#include <QQuickWindow>
#include <QtMath>
#include <qt_windows.h>
#include <dwmapi.h>
#include <windowsx.h>

namespace {
int resizeBorder(UINT dpi) {
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

// Some Windows desktops stop providing the extended caption when maximized.
// Check DWM itself before keeping that layout. Never synthesize button hits.
bool hasCaptionButtons(HWND hwnd, UINT dpi) {
    RECT outer{};
    if (!GetWindowRect(hwnd, &outer)) return false;
    const int y = outer.top + resizeBorder(dpi) + GetSystemMetricsForDpi(SM_CYCAPTION, dpi) / 2;
    bool minimize = false, maximize = false, close = false;
    for (int offset = 8; offset < 180; offset += 8) {
        LRESULT hit = 0;
        const int x = outer.right - MulDiv(offset, dpi, 96);
        if (!DwmDefWindowProc(hwnd, WM_NCHITTEST, 0, MAKELPARAM(x, y), &hit)) continue;
        if (hit == HTMINBUTTON) minimize = true;
        if (hit == HTMAXBUTTON) maximize = true;
        if (hit == HTCLOSE) close = true;
        if (minimize && maximize && close) return true;
    }
    return false;
}
}

// Qt 6.9's ExpandedClientAreaHint paints its own buttons. Keep the decorated
// HWND and let DWM draw and hit-test the real buttons, including Snap Layouts.
class WindowsCaption::Frame : public QObject, public QAbstractNativeEventFilter {
public:
    explicit Frame(QObject* parent) : QObject(parent) { qApp->installNativeEventFilter(this); }

    HWND hwnd = nullptr;
    QPointer<QQuickItem> search;
    int topMargin = 0;

    bool nativeEventFilter(const QByteArray&, void* message, qintptr* result) override {
        const auto* msg = static_cast<MSG*>(message);
        if (msg->hwnd != hwnd || !hwnd) return false;
        if (msg->message == WM_NCDESTROY) {
            hwnd = nullptr;
            topMargin = 0;
            return false;
        }
        if (!topMargin) return false;
        if (msg->message == WM_NCCALCSIZE && msg->wParam) {
            auto& client = reinterpret_cast<NCCALCSIZE_PARAMS*>(msg->lParam)->rgrc[0];
            const RECT outer = client;
            DefWindowProcW(hwnd, msg->message, msg->wParam, msg->lParam);
            // Only reclaim the caption. Maximized windows extend beyond the
            // work area by the system resize margin on all four sides.
            client.top = outer.top + (IsZoomed(hwnd) ? client.left - outer.left : 0);
            *result = 0;
            return true;
        }
        if (msg->message != WM_NCHITTEST && msg->message != WM_NCMOUSELEAVE) return false;
        LRESULT hit = 0;
        if (DwmDefWindowProc(hwnd, msg->message, msg->wParam, msg->lParam, &hit)) {
            *result = hit;
            return true;
        }
        if (msg->message != WM_NCHITTEST || !search || !search->window()) return false;
        POINT point{GET_X_LPARAM(msg->lParam), GET_Y_LPARAM(msg->lParam)};
        RECT client{};
        if (!ScreenToClient(hwnd, &point) || !GetClientRect(hwnd, &client) || !PtInRect(&client, point))
            return false; // system side and bottom resize borders
        const auto pos = QPointF(point.x, point.y) / search->window()->devicePixelRatio();
        if (!search->parentItem() || pos.y() >= search->parentItem()->height()) return false;
        const int border = resizeBorder(GetDpiForWindow(hwnd));
        if (!IsZoomed(hwnd) && point.y < border) {
            *result = point.x < border ? HTTOPLEFT : point.x >= client.right - border ? HTTOPRIGHT : HTTOP;
        } else {
            *result = search->contains(search->mapFromScene(pos)) ? HTCLIENT : HTCAPTION;
        }
        return true;
    }
};

bool WindowsCaption::configure(QQuickItem* search, bool requested, bool dark) {
    auto* window = search ? search->window() : nullptr;
    if (!window || !window->isVisible() || QGuiApplication::platformName() != u"windows") return false;
    const auto hwnd = reinterpret_cast<HWND>(window->winId());
    if (!hwnd) return false;
    if (!m_frame) m_frame = new Frame(this);
    m_frame->hwnd = hwnd;
    m_frame->search = search;
    const BOOL useDark = dark;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark));
    RECT buttons{};
    const bool measured = SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CAPTION_BUTTON_BOUNDS, &buttons, sizeof(buttons)))
                       && buttons.right > buttons.left;
    const UINT dpi = GetDpiForWindow(hwnd);
    const auto width = qCeil((measured ? buttons.right - buttons.left : 144.0 * dpi / 96)
                             / window->devicePixelRatio());
    if (m_buttonWidth != width) {
        m_buttonWidth = width;
        emit buttonWidthChanged();
    }
    // DWM clips the system buttons (including their hit targets) to this
    // margin. Use the complete native caption, even at fractional DPI.
    int top = requested ? GetSystemMetricsForDpi(SM_CYCAPTION, dpi) + resizeBorder(dpi) : 0;
    const int previous = m_frame->topMargin;
    if (!top && !previous) return false;
    // DWM may recreate the non-client area on activation or maximize at
    // unchanged DPI. Reapply the margin, but only relayout on mode changes.
    const MARGINS margins{0, 0, top, 0};
    if (FAILED(DwmExtendFrameIntoClientArea(hwnd, &margins)) && top) return previous > 0;
    if (top && IsZoomed(hwnd) && !hasCaptionButtons(hwnd, dpi)) {
        const MARGINS normal{};
        DwmExtendFrameIntoClientArea(hwnd, &normal);
        top = 0;
        if (!previous) return false;
    }
    m_frame->topMargin = top;
    if (previous && top) return true;
    const QSize size = window->size();
    if (!SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                      SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
        const MARGINS restore{0, 0, previous, 0};
        DwmExtendFrameIntoClientArea(hwnd, &restore);
        m_frame->topMargin = previous;
        return previous > 0;
    }
    if (!IsZoomed(hwnd) && !IsIconic(hwnd) && !IsWindowArranged(hwnd) && window->size() != size)
        window->resize(size);
    return top > 0;
}
