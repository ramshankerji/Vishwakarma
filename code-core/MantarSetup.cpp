// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
// Placeholder setup/installer executable for Mantar by Mission Vishwakarma.

#include <windows.h>

namespace {
constexpr const wchar_t* kWindowClass = L"MantarSetupPlaceholderWindow";
constexpr const wchar_t* kWindowTitle = L"Mantar Setup";
constexpr const wchar_t* kMessageText = L"Under Construction. Coming by H2 2027.";
constexpr int kOkButtonId = 1;

HFONT g_font = nullptr;

LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        NONCLIENTMETRICSW ncm{};
        ncm.cbSize = sizeof(ncm);
        if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
            g_font = CreateFontIndirectW(&ncm.lfMessageFont);
        }

        HWND label = CreateWindowExW(
            0, L"STATIC", kMessageText,
            WS_CHILD | WS_VISIBLE | SS_CENTER,
            24, 48, 392, 32, hWnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        HWND button = CreateWindowExW(
            0, L"BUTTON", L"OK",
            WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
            175, 100, 90, 30, hWnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kOkButtonId)),
            GetModuleHandleW(nullptr), nullptr);

        if (g_font) {
            SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
            SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
        }
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == kOkButtonId) {
            DestroyWindow(hWnd);
            return 0;
        }
        break;
    case WM_DESTROY:
        if (g_font) {
            DeleteObject(g_font);
            g_font = nullptr;
        }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}
} // namespace

int WINAPI wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int nCmdShow) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kWindowClass;

    if (!RegisterClassExW(&wc)) return 1;

    constexpr int kClientW = 440;
    constexpr int kClientH = 156;
    RECT rc{ 0, 0, kClientW, kClientH };
    constexpr DWORD kStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, kStyle, FALSE);
    const int winW = rc.right - rc.left;
    const int winH = rc.bottom - rc.top;
    const int x = (GetSystemMetrics(SM_CXSCREEN) - winW) / 2;
    const int y = (GetSystemMetrics(SM_CYSCREEN) - winH) / 2;

    HWND hWnd = CreateWindowExW(
        0, kWindowClass, kWindowTitle, kStyle,
        x, y, winW, winH, nullptr, nullptr, hInstance, nullptr);
    if (!hWnd) return 1;

    ShowWindow(hWnd, nCmdShow);
    UpdateWindow(hWnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hWnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return static_cast<int>(msg.wParam);
}
