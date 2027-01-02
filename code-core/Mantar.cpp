// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
// Core DLL placeholder for Mantar by Mission Vishwakarma (loaded by Mantar.exe).
// Exports VishwakarmaMain so Mantar ships on the full v2 auto-updating launcher architecture
// from day one and transitions smoothly when full Mantar functionality lands in H2 2027.

#include "LauncherHostApi.h"
#include <windows.h>

namespace {
constexpr const wchar_t* kWindowClass = L"MantarPlaceholderWindow";
constexpr const wchar_t* kWindowTitle = L"Mantar by Mission Vishwakarma";
constexpr const wchar_t* kMessageText = L"Under Construction. Coming by H2 2027.";
constexpr const wchar_t* kLegalNoticeText =
    L"Copyright (C) 2026-2027 Ram Shanker & contributors.\r\n"
    L"Licensed under GNU AGPLv3+ with ABSOLUTELY NO WARRANTY.\r\n"
    L"Source: https://github.com/ramshankerji/Vishwakarma\r\n"
    L"Third-party notices: OpenSourceLicenses\\";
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
            24, 24, 432, 28, hWnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        HWND legalLabel = CreateWindowExW(
            0, L"STATIC", kLegalNoticeText,
            WS_CHILD | WS_VISIBLE | SS_CENTER,
            24, 62, 432, 76, hWnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        HWND button = CreateWindowExW(
            0, L"BUTTON", L"OK",
            WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
            195, 156, 90, 30, hWnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kOkButtonId)),
            GetModuleHandleW(nullptr), nullptr);

        if (g_font) {
            SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
            SendMessageW(legalLabel, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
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

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

extern "C" __declspec(dllexport) int __cdecl VishwakarmaMain(
    HINSTANCE hInstance, LPWSTR lpCmdLine, int nCmdShow, const VishwakarmaHostApi* hostApi) {
    (void)lpCmdLine;
    if (!hostApi || hostApi->structSize < sizeof(VishwakarmaHostApi) ||
        hostApi->apiVersion != VISHWAKARMA_HOST_API_VERSION) {
        return 1;
    }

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

    constexpr int kClientW = 480;
    constexpr int kClientH = 208;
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

    // Window created and displayed cleanly: clear the launcher's rollback attempt counter.
    if (hostApi->MarkLaunchHealthy) hostApi->MarkLaunchHealthy();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hWnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }
    return static_cast<int>(msg.wParam);
}
