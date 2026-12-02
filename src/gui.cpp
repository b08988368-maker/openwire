// OpenWire control panel: Win32 + GDI+, dark theme, no external UI framework.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <gdiplus.h>
#include <dwmapi.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "server.h"

using namespace Gdiplus;

#ifdef _MSC_VER
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "dwmapi.lib")
#endif

namespace {

constexpr ARGB kBg      = 0xFF06080B;
constexpr ARGB kCard    = 0xFF0D1218;
constexpr ARGB kCardHi  = 0xFF111820;
constexpr ARGB kStroke  = 0xFF1B242E;
constexpr ARGB kStrokeHi= 0xFF2A3846;
constexpr ARGB kAccent  = 0xFF6EE7B7;
constexpr ARGB kAccent2 = 0xFF38BDF8;
constexpr ARGB kOnAccent= 0xFF04140E;
constexpr ARGB kText    = 0xFFEAF0F6;
constexpr ARGB kDim     = 0xFF7D8794;
constexpr ARGB kFaint   = 0xFF4A5561;
constexpr ARGB kWarn    = 0xFFF5A524;

constexpr int kIconId = 101;

constexpr UINT WM_TRAY     = WM_APP + 1;
constexpr UINT WM_LOG      = WM_APP + 2;
constexpr UINT_PTR TIMER_UI = 1;

const uint32_t kQualities[] = {64000, 128000, 256000, 510000};
const wchar_t* kQualityNames[] = {L"64 kbps", L"128 kbps", L"256 kbps", L"510 kbps"};
const wchar_t* kQualityShort[] = {L"64", L"128", L"256", L"510"};

Server g_server;
HWND g_hwnd = nullptr;
ULONG_PTR g_token = 0;
HICON g_trayIcon = nullptr;
bool g_trayIconOwned = false;
UINT g_taskbarCreated = 0;

Font* fTitle = nullptr;
Font* fSub = nullptr;
Font* fLabel = nullptr;
Font* fBody = nullptr;
Font* fBodyBold = nullptr;
Font* fMono = nullptr;
Font* fNum = nullptr;

std::deque<std::wstring> g_log;
std::mutex g_logMu;

std::string g_localIp;
std::wstring g_name = L"studio";
std::wstring g_port = L"47810";
std::vector<AudioDevice> g_devices;
int g_device = 0;
int g_quality = 2;
int g_focus = 0;          // 0 none, 1 name, 2 port
int g_hover = 0;
bool g_quitting = false;
float g_meterShown = 0.f;

RECT rCardA{}, rCardB{}, rCardC{}, rCardD{};
RECT rName{}, rPort{}, rQuality{}, rDevice{}, rButton{}, rMeter{};
RECT rQual[4]{};

// ---------------------------------------------------------------- helpers

std::wstring Widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), out.data(), n);
    return out;
}

void PushLog(const std::wstring& line) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t stamp[16];
    swprintf_s(stamp, L"%02u:%02u:%02u  ", st.wHour, st.wMinute, st.wSecond);
    {
        std::lock_guard lk(g_logMu);
        g_log.push_back(std::wstring(stamp) + line);
        while (g_log.size() > 200) g_log.pop_front();
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_LOG, 0, 0);
}

RectF F(const RECT& r) {
    return RectF(REAL(r.left), REAL(r.top), REAL(r.right - r.left), REAL(r.bottom - r.top));
}

void RoundPath(GraphicsPath& p, const RectF& r, float rad) {
    const float d = rad * 2.f;
    p.Reset();
    p.AddArc(r.X, r.Y, d, d, 180.f, 90.f);
    p.AddArc(r.X + r.Width - d, r.Y, d, d, 270.f, 90.f);
    p.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0.f, 90.f);
    p.AddArc(r.X, r.Y + r.Height - d, d, d, 90.f, 90.f);
    p.CloseFigure();
}

void FillRound(Graphics& g, const RectF& r, float rad, ARGB color) {
    GraphicsPath p;
    RoundPath(p, r, rad);
    SolidBrush b{Color(color)};
    g.FillPath(&b, &p);
}

void StrokeRound(Graphics& g, const RectF& r, float rad, ARGB color, float width) {
    GraphicsPath p;
    RoundPath(p, r, rad);
    Pen pen{Color(color), width};
    g.DrawPath(&pen, &p);
}

void Label(Graphics& g, const std::wstring& s, const RectF& r, ARGB color = kDim) {
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentNear);
    fmt.SetLineAlignment(StringAlignmentCenter);
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    SolidBrush b{Color(color)};
    g.DrawString(s.c_str(), int(s.size()), fLabel, r, &fmt, &b);
}

void Text(Graphics& g, const std::wstring& s, const RectF& r, Font* font, ARGB color,
          StringAlignment align = StringAlignmentNear) {
    StringFormat fmt;
    fmt.SetAlignment(align);
    fmt.SetLineAlignment(StringAlignmentCenter);
    fmt.SetTrimming(StringTrimmingEllipsisCharacter);
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    SolidBrush b{Color(color)};
    g.DrawString(s.c_str(), int(s.size()), font, r, &fmt, &b);
}

void Field(Graphics& g, const RECT& box, const std::wstring& value, bool focused,
           ARGB textColor, const std::wstring& chevron = L"") {
    FillRound(g, F(box), 12.f, kCard);
    StrokeRound(g, F(box), 12.f, focused ? kAccent : kStroke, focused ? 1.6f : 1.f);

    RECT inner = box;
    inner.left += 14;
    inner.right -= (chevron.empty() ? 12 : 34);

    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentNear);
    fmt.SetLineAlignment(StringAlignmentCenter);
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    fmt.SetTrimming(StringTrimmingEllipsisCharacter);
    SolidBrush b{Color(textColor)};
    g.DrawString(value.c_str(), int(value.size()), fBody, F(inner), &fmt, &b);

    if (focused) {
        RectF bounds;
        g.MeasureString(value.c_str(), int(value.size()), fBody, PointF(0, 0), &fmt, &bounds);
        const float x = REAL(inner.left) + bounds.Width;
        Pen caret{Color(kAccent), 1.4f};
        g.DrawLine(&caret, x + 1.f, REAL(box.top + 10), x + 1.f, REAL(box.bottom - 10));
    }
    if (!chevron.empty()) {
        RECT cr = box;
        cr.left = cr.right - 30;
        Text(g, chevron, F(cr), fBody, kDim, StringAlignmentCenter);
    }
}

std::wstring FormatUptime(uint64_t ms) {
    const uint64_t s = ms / 1000;
    wchar_t buf[32];
    swprintf_s(buf, L"%llu:%02llu:%02llu",
               (unsigned long long)(s / 3600),
               (unsigned long long)((s / 60) % 60),
               (unsigned long long)(s % 60));
    return buf;
}

// First non-loopback IPv4 on an up adapter: the address to type into the phone.
std::string LocalIPv4() {
    // INCLUDE_GATEWAYS is required: without it FirstGatewayAddress is always null.
    const ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST |
                        GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size = 0;
    if (GetAdaptersAddresses(AF_INET, flags, nullptr, nullptr, &size) != ERROR_BUFFER_OVERFLOW) {
        return std::string();
    }
    std::vector<unsigned char> buf(size);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    if (GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size) != NO_ERROR) {
        return std::string();
    }
    // Prefer an RFC1918 address on an adapter that has a gateway: VPN tunnels
    // advertise CGNAT ranges (100.64/10) and would send the phone to a dead end.
    std::string fallback;
    for (auto* a = addrs; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        const bool routed = a->FirstGatewayAddress != nullptr;

        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            const auto* sa = reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr);
            if (!sa || sa->sin_family != AF_INET) continue;
            char ip[64] = {0};
            if (!inet_ntop(AF_INET, &sa->sin_addr, ip, sizeof ip)) continue;

            const uint32_t v = ntohl(sa->sin_addr.s_addr);
            const bool linkLocal = (v >> 16) == 0xA9FE;                  // 169.254/16
            const bool privateNet = (v >> 24) == 10 ||
                                    (v >> 20) == 0xAC1 ||                 // 172.16/12
                                    (v >> 16) == 0xC0A8;                  // 192.168/16
            if (linkLocal) continue;

            if (privateNet && routed) return std::string(ip);
            if (fallback.empty()) fallback = ip;
        }
    }
    return fallback;
}

// The mark, same geometry as the icon and the Android vector: origin dot at
// (34,74) in a 108-unit square, three arcs sweeping the upper-right quadrant.
void DrawLogo(Graphics& g, float x, float y, float size) {
    const GraphicsState st = g.Save();
    g.TranslateTransform(x, y);
    g.ScaleTransform(size / 108.f, size / 108.f);

    const float radii[3] = {20.f, 32.f, 44.f};
    const BYTE alphas[3] = {255, 205, 135};
    const PointF from(24.f, 24.f);
    const PointF to(80.f, 80.f);

    for (int i = 0; i < 3; ++i) {
        const REAL r = radii[i];
        const RectF box(34.f - r, 74.f - r, r * 2.f, r * 2.f);
        LinearGradientBrush brush(from, to,
                                  Color(alphas[i], 110, 231, 183),
                                  Color(alphas[i], 56, 189, 248));
        Pen pen(&brush, 8.f);
        pen.SetStartCap(LineCapFlat);
        pen.SetEndCap(LineCapFlat);
        g.DrawArc(&pen, box, -90.f, 90.f);
    }

    LinearGradientBrush dotBrush(from, to, Color(255, 110, 231, 183), Color(255, 56, 189, 248));
    g.FillEllipse(&dotBrush, RectF(24.f, 64.f, 20.f, 20.f));

    g.Restore(st);
}

// ---------------------------------------------------------------- layout

void Layout(int W, int H) {
    const int pad = 26, gap = 16;
    const int top = 86;
    const int footerH = 30;
    const int bottom = H - pad - footerH;

    int leftW = 440;
    if (W - 2 * pad - gap - leftW < 460) leftW = (W - 2 * pad - gap) / 2;
    const int rightX = pad + leftW + gap;
    const int rightW = W - pad - rightX;

    int row1H = int(float(bottom - top - gap) * 0.66f);
    if (row1H < 300) row1H = 300;
    if (row1H > bottom - top - gap - 140) row1H = bottom - top - gap - 140;

    rCardA = {pad, top, pad + leftW, top + row1H};
    rCardB = {rightX, top, rightX + rightW, top + row1H};
    rCardC = {pad, top + row1H + gap, pad + leftW, bottom};
    rCardD = {rightX, top + row1H + gap, rightX + rightW, bottom};

    const int x0 = rCardA.left + 22, x1 = rCardA.right - 22;
    rName    = {x0, rCardA.top + 96, x1, rCardA.top + 132};
    rPort    = {x0, rCardA.top + 168, x0 + 96, rCardA.top + 204};
    rQuality = {x0 + 106, rCardA.top + 168, x1, rCardA.top + 204};
    rDevice  = {x0, rCardA.top + 244, x1, rCardA.top + 280};
    rButton  = {x0, rCardA.bottom - 52, x1, rCardA.bottom - 12};

    const int qw = (rQuality.right - rQuality.left - 18) / 4;
    for (int i = 0; i < 4; ++i) {
        rQual[i] = {rQuality.left + i * (qw + 6), rQuality.top,
                    rQuality.left + i * (qw + 6) + qw, rQuality.bottom};
    }

    rMeter = rCardB;
}

// ---------------------------------------------------------------- paint

void Pill(Graphics& g, const RECT& box, const std::wstring& s, bool on) {
    const RectF r = F(box);
    if (on) {
        GraphicsPath p;
        RoundPath(p, r, 10.f);
        LinearGradientBrush br(r, Color(kAccent), Color(kAccent2), LinearGradientModeHorizontal);
        g.FillPath(&br, &p);
        Text(g, s, r, fLabel, kOnAccent, StringAlignmentCenter);
    } else {
        FillRound(g, r, 10.f, kCard);
        StrokeRound(g, r, 10.f, kStroke, 1.f);
        Text(g, s, r, fLabel, kDim, StringAlignmentCenter);
    }
}

// The panel's hero: same ring language as the phone's SignalCore, driven by the
// real captured RMS.
void DrawRing(Graphics& g, float cx, float cy, float rad, float level, bool live) {
    if (live) {
        GraphicsPath glow;
        const float gr = rad * 1.28f;
        glow.AddEllipse(cx - gr, cy - gr, gr * 2.f, gr * 2.f);
        PathGradientBrush pg(&glow);
        pg.SetCenterColor(Color(30, 110, 231, 183));
        Color surround[1] = {Color(0, 110, 231, 183)};
        int count = 1;
        pg.SetSurroundColors(surround, &count);
        g.FillPath(&pg, &glow);
    }

    Pen track(Color(kStroke), 1.6f);
    g.DrawEllipse(&track, cx - rad, cy - rad, rad * 2.f, rad * 2.f);

    const double pi = 3.14159265358979323846;
    const int ticks = 60;
    for (int i = 0; i < ticks; ++i) {
        const double a = (i * 2.0 * pi / ticks) - pi / 2.0;
        const bool on = i < int(level * ticks);
        Pen t(on ? Color(kAccent) : Color(kStroke), 2.2f);
        t.SetStartCap(LineCapRound);
        t.SetEndCap(LineCapRound);
        const float r0 = rad + 5.f;
        const float r1 = rad + (on ? 12.f : 9.f);
        g.DrawLine(&t, cx + float(std::cos(a)) * r0, cy + float(std::sin(a)) * r0,
                       cx + float(std::cos(a)) * r1, cy + float(std::sin(a)) * r1);
    }

    const float inner = rad - 8.f;
    const RectF box(cx - inner, cy - inner, inner * 2.f, inner * 2.f);
    LinearGradientBrush br(box, Color(kAccent), Color(kAccent2), LinearGradientModeForwardDiagonal);
    Pen arc(&br, 4.5f);
    arc.SetStartCap(LineCapRound);
    arc.SetEndCap(LineCapRound);
    // Below a hair of signal, a round-capped zero-length arc still draws a dot.
    if (level > 0.004f) g.DrawArc(&arc, box, 135.f, 270.f * level);
}

void PaintAll(Graphics& g, int W, int H) {
    g.Clear(Color(kBg));
    Layout(W, H);

    const auto st = g_server.stats();
    const bool live = st.running;

    // Level eases toward the measured RMS; a hard value flickers.
    const float target = g_server.level();
    g_meterShown += (target - g_meterShown) * 0.20f;
    if (std::fabs(target - g_meterShown) < 0.004f) g_meterShown = target;

    // ---- header
    DrawLogo(g, 26.f, 22.f, 36.f);
    Text(g, L"OpenWire", RectF(74, 14, 420, 42), fTitle, kText);
    Text(g, L"wireless audio " + std::wstring(1, wchar_t(0x00B7)) + L" windows server",
         RectF(76, 52, 420, 22), fSub, kDim);

    {
        const std::wstring word = live ? L"LIVE" : L"STOPPED";
        const RectF box(REAL(W) - 26.f - 96.f, 22.f, 96.f, 28.f);
        FillRound(g, box, 14.f, kCardHi);
        StrokeRound(g, box, 14.f, live ? kAccent : kStroke, 1.f);
        Text(g, word, box, fLabel, live ? kAccent : kDim, StringAlignmentCenter);
    }
    if (!g_localIp.empty()) {
        Text(g, Widen(g_localIp) + L":" + g_port, RectF(REAL(W) - 400.f, 56.f, 374.f, 20.f),
             fMono, kAccent, StringAlignmentFar);
    }

    // ---- card A: server settings
    FillRound(g, F(rCardA), 20.f, kCard);
    StrokeRound(g, F(rCardA), 20.f, kStroke, 1.f);

    const float ax = REAL(rCardA.left) + 22.f;
    const float ay = REAL(rCardA.top);
    Label(g, L"SERVER", RectF(ax, ay + 16, 200, 18), kDim);

    {
        SolidBrush dot{Color(live ? kAccent : kStroke)};
        g.FillEllipse(&dot, ax, ay + 46.f, 8.f, 8.f);
        Text(g, live ? L"listening" : L"stopped",
             RectF(ax + 16, ay + 38, 260, 22), fSub, live ? kAccent : kDim);
    }

    Label(g, L"NAME", RectF(ax, ay + 78, 200, 16));
    Field(g, rName, g_name, g_focus == 1, live ? kDim : kText);

    Label(g, L"PORT", RectF(ax, ay + 150, 100, 16));
    Field(g, rPort, g_port, g_focus == 2, live ? kDim : kText);

    Label(g, L"QUALITY", RectF(REAL(rQuality.left), ay + 150, 200, 16));
    for (int i = 0; i < 4; ++i) Pill(g, rQual[i], kQualityShort[i], i == g_quality);

    Label(g, L"CAPTURE", RectF(ax, ay + 226, 200, 16));
    const std::wstring deviceName = (g_device >= 0 && g_device < int(g_devices.size()))
        ? g_devices[size_t(g_device)].name
        : L"no render device";
    Field(g, rDevice, deviceName, false, kDim, L"\u25BE");

    {
        const RectF btn = F(rButton);
        if (live) {
            FillRound(g, btn, 12.f, kCardHi);
            StrokeRound(g, btn, 12.f, kStrokeHi, 1.f);
            Text(g, L"Stop server", btn, fBodyBold, kText, StringAlignmentCenter);
        } else {
            GraphicsPath p;
            RoundPath(p, btn, 12.f);
            LinearGradientBrush br(btn, Color(kAccent), Color(kAccent2), LinearGradientModeHorizontal);
            g.FillPath(&br, &p);
            Text(g, L"Start server", btn, fBodyBold, kOnAccent, StringAlignmentCenter);
        }
    }

    // ---- card B: the hero readout
    FillRound(g, F(rCardB), 20.f, kCard);
    StrokeRound(g, F(rCardB), 20.f, kStroke, 1.f);

    const float cx = REAL(rCardB.left) + 128.f;
    const float cy = REAL(rCardB.top + rCardB.bottom) / 2.f;
    float rad = REAL(rCardB.bottom - rCardB.top) / 2.f - 26.f;
    if (rad > 96.f) rad = 96.f;
    if (rad < 40.f) rad = 40.f;
    DrawRing(g, cx, cy, rad, g_meterShown, live);

    {
        wchar_t pct[8];
        swprintf_s(pct, L"%d%%", int(g_meterShown * 100.f + 0.5f));
        Text(g, pct, RectF(cx - rad, cy - 30, rad * 2, 36), fNum,
             live ? kText : kDim, StringAlignmentCenter);
        Text(g, L"OUTPUT", RectF(cx - rad, cy + 6, rad * 2, 16), fLabel, kFaint,
             StringAlignmentCenter);
    }

    const float sx = REAL(rCardB.left) + 250.f;
    const float sw = REAL(rCardB.right) - sx - 24.f;
    float sy = REAL(rCardB.top) + 32.f;

    Text(g, live ? L"LISTENING" : L"STOPPED", RectF(sx, sy, sw, 18), fLabel,
         live ? kAccent : kDim);
    sy += 26.f;

    {
        wchar_t n[16];
        swprintf_s(n, L"%u", st.clients);
        Text(g, n, RectF(sx, sy, 90, 48), fNum, kText);
        Text(g, st.clients == 1 ? L"client" : L"clients",
             RectF(sx + 52, sy + 16, 200, 22), fSub, kDim);
    }
    sy += 68.f;

    auto row = [&](const wchar_t* key, const std::wstring& value, ARGB color) {
        Text(g, key, RectF(sx, sy, 96, 20), fSub, kFaint);
        Text(g, value, RectF(sx + 98, sy, sw - 98, 20), fMono, color);
        sy += 24.f;
    };
    row(L"address", g_localIp.empty() ? std::wstring(L"-") : Widen(g_localIp), kText);
    row(L"tcp", g_port, kText);
    row(L"udp", std::to_wstring(int(st.udpPort)), kText);
    row(L"uptime", live ? FormatUptime(st.uptimeMs) : std::wstring(L"-"), kText);

    // ---- card C: clients
    FillRound(g, F(rCardC), 20.f, kCard);
    StrokeRound(g, F(rCardC), 20.f, kStroke, 1.f);
    Label(g, L"CLIENTS", RectF(REAL(rCardC.left) + 22, REAL(rCardC.top) + 18, 200, 18), kDim);
    {
        wchar_t count[32];
        swprintf_s(count, L"%u connected", st.clients);
        Text(g, count, RectF(REAL(rCardC.left), REAL(rCardC.top) + 18,
                             REAL(rCardC.right - rCardC.left) - 22, 18),
             fSub, st.clients ? kAccent : kDim, StringAlignmentFar);
    }

    const auto clients = g_server.clients();
    float ry = REAL(rCardC.top) + 50;
    if (clients.empty()) {
        Text(g, L"No clients yet. Open the app on your phone.",
             RectF(REAL(rCardC.left) + 22, ry, REAL(rCardC.right - rCardC.left) - 44, 24),
             fSub, kDim);
    } else {
        for (size_t i = 0; i < clients.size() && ry + 44 < REAL(rCardC.bottom) - 8; ++i) {
            const auto& c = clients[i];
            FillRound(g, RectF(REAL(rCardC.left) + 16, ry,
                               REAL(rCardC.right - rCardC.left) - 32, 38), 10.f, kBg);
            Text(g, Widen(c.ip), RectF(REAL(rCardC.left) + 28, ry, 190, 38), fMono, kText);

            const std::wstring mode = c.codec == 1
                ? std::wstring(L"pcm")
                : std::to_wstring(c.kbps / 1000) + L" kbps";
            Text(g, mode, RectF(REAL(rCardC.right) - 236, ry, 110, 38), fSub, kAccent);

            wchar_t pk[48];
            swprintf_s(pk, L"%.1f MB", double(c.bytes) / (1024.0 * 1024.0));
            Text(g, pk, RectF(REAL(rCardC.right) - 120, ry, 96, 38), fSub, kDim,
                 StringAlignmentFar);
            ry += 44;
        }
    }

    // ---- card D: log
    FillRound(g, F(rCardD), 20.f, kCard);
    StrokeRound(g, F(rCardD), 20.f, kStroke, 1.f);
    Label(g, L"LOG", RectF(REAL(rCardD.left) + 22, REAL(rCardD.top) + 18, 200, 18), kDim);

    {
        std::lock_guard lk(g_logMu);
        const int maxLines = int((REAL(rCardD.bottom) - REAL(rCardD.top) - 58) / 18);
        const int count = int(g_log.size());
        const int first = count > maxLines ? count - maxLines : 0;
        float ly = REAL(rCardD.top) + 42;
        for (int i = first; i < count; ++i) {
            Text(g, g_log[size_t(i)],
                 RectF(REAL(rCardD.left) + 22, ly, REAL(rCardD.right - rCardD.left) - 44, 18),
                 fMono, kDim);
            ly += 18;
        }
    }

    // ---- footer
    {
        const std::wstring dot(1, wchar_t(0x00B7));
        Text(g, L"openwire 1.0  " + dot + L"  udp + jitter buffer",
             RectF(26, REAL(H) - 40, 420, 18), fSub, kFaint);
        Text(g, L"opus + pcm  " + dot + L"  v2",
             RectF(REAL(W) - 326, REAL(H) - 40, 300, 18), fSub, kFaint, StringAlignmentFar);
    }
}

void OnPaint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(mem, bmp);
    {
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
        PaintAll(g, rc.right, rc.bottom);
    }
    BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);

    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

// ---------------------------------------------------------------- settings

std::wstring SettingsPath() {
    PWSTR roaming = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming))) {
        dir = roaming;
        CoTaskMemFree(roaming);
    }
    if (dir.empty()) return L"";
    dir += L"\\OpenWire";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\settings.ini";
}

void LoadSettings() {
    const std::wstring path = SettingsPath();
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;

    wchar_t name[128] = {0};
    GetPrivateProfileStringW(L"server", L"name", L"studio", name, 128, path.c_str());
    g_name = name;

    const int port = GetPrivateProfileIntW(L"server", L"port", 47810, path.c_str());
    g_port = std::to_wstring(port);

    g_quality = GetPrivateProfileIntW(L"server", L"quality", 1, path.c_str());
    if (g_quality < 0 || g_quality > 3) g_quality = 1;

    g_device = GetPrivateProfileIntW(L"server", L"device", 0, path.c_str());
    // A saved index outlives the endpoint it pointed at: unplug a headset and
    // the list gets shorter than the number on disk. Indexing the vector with it
    // read past the end while painting and killed the process before the window
    // was ever drawn. GetPrivateProfileIntW returns UINT, so a huge value also
    // arrives here as a negative int.
    if (g_device < 0 || g_device >= int(g_devices.size())) g_device = 0;
}

void SaveSettings() {
    const std::wstring path = SettingsPath();
    if (path.empty()) return;
    WritePrivateProfileStringW(L"server", L"name", g_name.c_str(), path.c_str());
    WritePrivateProfileStringW(L"server", L"port", g_port.c_str(), path.c_str());
    WritePrivateProfileStringW(L"server", L"quality", std::to_wstring(g_quality).c_str(), path.c_str());
    WritePrivateProfileStringW(L"server", L"device", std::to_wstring(g_device).c_str(), path.c_str());
}

// ---------------------------------------------------------------- actions

void UpdateTitle() {
    std::wstring t = L"OpenWire";
    if (g_server.running()) t += L" — listening on " + g_port;
    SetWindowTextW(g_hwnd, t.c_str());
}

void ToggleServer() {
    if (g_server.running()) {
        g_server.stop();
        UpdateTitle();
        InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }

    const int port = _wtoi(g_port.c_str());
    if (port < 1024 || port > 65535) {
        PushLog(L"port must be between 1024 and 65535");
        return;
    }

    std::string name(g_name.begin(), g_name.end());
    std::wstring deviceId;
    if (g_device >= 0 && g_device < int(g_devices.size())) deviceId = g_devices[size_t(g_device)].id;

    g_server.setMaxKbps(kQualities[g_quality]);
    if (!g_server.start(uint16_t(port), name, deviceId)) {
        PushLog(L"failed to start: port busy or capture unavailable");
    } else {
        PushLog(L"started on port " + std::to_wstring(port));
    }
    UpdateTitle();
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

void ShowDeviceMenu() {
    HMENU menu = CreatePopupMenu();
    for (size_t i = 0; i < g_devices.size(); ++i) {
        AppendMenuW(menu, MF_STRING | (int(i) == g_device ? MF_CHECKED : 0),
                    UINT_PTR(1 + i), g_devices[i].name.c_str());
    }
    POINT pt;
    GetCursorPos(&pt);
    const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN, pt.x, pt.y, 0, g_hwnd, nullptr);
    DestroyMenu(menu);
    if (cmd >= 1 && cmd <= int(g_devices.size())) {
        g_device = cmd - 1;
        PushLog(L"device: " + g_devices[size_t(g_device)].name);
        if (g_server.running()) {
            g_server.stop();
            ToggleServer();
        }
        InvalidateRect(g_hwnd, nullptr, FALSE);
    }
}


// ---------------------------------------------------------------- window

void AddTray(HWND hwnd) {
    if (!g_trayIcon) {
        g_trayIcon = reinterpret_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),
                                                       MAKEINTRESOURCEW(kIconId),
                                                       IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
        g_trayIconOwned = g_trayIcon != nullptr;
        if (!g_trayIcon) g_trayIcon = LoadIconW(nullptr, IDI_APPLICATION);
    }
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof n;
    n.hWnd = hwnd;
    n.uID = 1;
    n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = g_trayIcon;
    lstrcpynW(n.szTip, L"OpenWire — wireless audio", 128);
    // The shell refuses NIM_ADD while it is restarting or the tray is full. The
    // return was discarded, which left a process that hides on close with no
    // icon to bring it back and no way to reach Quit.
    if (!Shell_NotifyIconW(NIM_ADD, &n)) PushLog(L"tray icon could not be added");
}

void RemoveTray(HWND hwnd) {
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof n;
    n.hWnd = hwnd;
    n.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &n);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // Explorer restarting sends this to every top-level window and drops every
    // tray icon on the way out. Without re-adding here the icon was gone for
    // good, and the panel hides on close.
    if (g_taskbarCreated != 0 && msg == g_taskbarCreated) {
        AddTray(hwnd);
        return 0;
    }

    switch (msg) {
    case WM_CREATE:
        SetTimer(hwnd, TIMER_UI, 40, nullptr);
        AddTray(hwnd);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        OnPaint(hwnd);
        return 0;

    case WM_TIMER:
        if (wp == TIMER_UI) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_LOG:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_MOUSEMOVE: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        int hover = 0;
        if (PtInRect(&rButton, p)) hover = 1;
        else if (PtInRect(&rName, p)) hover = 2;
        else if (PtInRect(&rPort, p)) hover = 3;
        else if (PtInRect(&rDevice, p)) hover = 4;
        else if (PtInRect(&rQuality, p)) hover = 5;
        if (hover != g_hover) {
            g_hover = hover;
            SetCursor(LoadCursorW(nullptr, hover ? IDC_HAND : IDC_ARROW));
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, g_hover ? IDC_HAND : IDC_ARROW));
        return TRUE;

    case WM_LBUTTONDOWN: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        g_focus = 0;
        if (PtInRect(&rButton, p)) ToggleServer();
        else if (PtInRect(&rName, p)) g_focus = 1;
        else if (PtInRect(&rPort, p)) g_focus = 2;
        else if (PtInRect(&rDevice, p)) ShowDeviceMenu();
        else if (PtInRect(&rQuality, p)) {
            for (int i = 0; i < 4; ++i) {
                if (!PtInRect(&rQual[i], p)) continue;
                g_quality = i;
                g_server.setMaxKbps(kQualities[i]);
                PushLog(L"max quality: " + std::wstring(kQualityNames[i]));
                break;
            }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_CHAR: {
        if (g_focus == 0) return 0;
        const wchar_t ch = wchar_t(wp);
        if (ch == L'\b') {
            std::wstring& target = (g_focus == 1) ? g_name : g_port;
            if (!target.empty()) target.pop_back();
        } else if (ch >= 32 && ch < 127) {
            std::wstring& target = (g_focus == 1) ? g_name : g_port;
            if (g_focus == 2 && (ch < L'0' || ch > L'9')) return 0;
            if (target.size() < (g_focus == 1 ? 40u : 5u)) target.push_back(ch);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_KEYDOWN:
        if (wp == VK_RETURN) {
            ToggleServer();
            return 0;
        }
        if (wp == VK_ESCAPE) {
            g_focus = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;

    case WM_TRAY:
        if (lp == WM_LBUTTONDBLCLK) {
            // SW_SHOW on a window that was minimised leaves it minimised: the
            // panel stayed an off-screen 160x28 rect and the tray icon could not
            // bring it back. SW_RESTORE clears iconic.
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
        } else if (lp == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, 200, L"Show OpenWire");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, 201, L"Quit");
            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd, nullptr);
            DestroyMenu(menu);
            if (cmd == 200) {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            } else if (cmd == 201) {
                g_quitting = true;
                DestroyWindow(hwnd);
            }
        }
        return 0;

    case WM_CLOSE:
        if (g_quitting) DestroyWindow(hwnd);
        else ShowWindow(hwnd, SW_HIDE);
        return 0;

    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) ShowWindow(hwnd, SW_HIDE);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_DESTROY:
        SaveSettings();
        g_server.stop();
        RemoveTray(hwnd);
        if (g_trayIconOwned && g_trayIcon) {
            DestroyIcon(g_trayIcon);
            g_trayIcon = nullptr;
        }
        KillTimer(hwnd, TIMER_UI);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    SetProcessDPIAware();

    // A second copy would start a second server, a second tray icon and a second
    // writer of settings.ini. Bring the panel that already exists forward instead.
    HANDLE once = CreateMutexW(nullptr, FALSE, L"Local\\OpenWirePanel");
    if (once && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND prev = FindWindowW(L"OpenWireWindow", nullptr)) {
            ShowWindow(prev, SW_RESTORE);
            SetForegroundWindow(prev);
        }
        return 0;
    }
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    GdiplusStartupInput input;
    if (GdiplusStartup(&g_token, &input, nullptr) != Ok) return 1;

    fTitle = new Font(L"Segoe UI", 30.f, FontStyleBold, UnitPixel);
    fSub = new Font(L"Segoe UI", 13.f, FontStyleRegular, UnitPixel);
    fLabel = new Font(L"Segoe UI", 11.f, FontStyleBold, UnitPixel);
    fBody = new Font(L"Segoe UI", 14.f, FontStyleRegular, UnitPixel);
    fBodyBold = new Font(L"Segoe UI", 14.f, FontStyleBold, UnitPixel);
    fMono = new Font(L"Consolas", 13.f, FontStyleRegular, UnitPixel);
    fNum = new Font(L"Segoe UI", 30.f, FontStyleBold, UnitPixel);

    g_devices = Server::audioDevices();
    g_localIp = LocalIPv4();
    LoadSettings();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(kIconId));
    wc.hIconSm = reinterpret_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(kIconId),
                                                    IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"OpenWireWindow";
    wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);

    g_hwnd = CreateWindowExW(
        0, L"OpenWireWindow", L"OpenWire", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1100, 730,
        nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;

    // Dark title bar: build 18985+ honours attribute 20, earlier builds 19.
    BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(g_hwnd, 20, &dark, sizeof dark))) {
        DwmSetWindowAttribute(g_hwnd, 19, &dark, sizeof dark);
    }

    g_server.setLogger([](const std::string& line) { PushLog(Widen(line)); });

    // A launcher can hand us SW_SHOWMINIMIZED, SW_SHOWMINNOACTIVE or SW_SHOWDEFAULT
    // (which defers to STARTUPINFO and can also be minimized). Any of those left the
    // panel hidden in the tray with the server already running, which looks like the
    // app never started. The panel always opens on screen; the tray icon is for
    // minimising it later, not for launching it.
    (void)show;
    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    ShowWindow(g_hwnd, SW_RESTORE);
    SetForegroundWindow(g_hwnd);
    UpdateWindow(g_hwnd);
    UpdateTitle();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_server.stop();

    delete fTitle;
    delete fSub;
    delete fLabel;
    delete fBody;
    delete fBodyBold;
    delete fMono;
    delete fNum;
    GdiplusShutdown(g_token);
    return 0;
}
