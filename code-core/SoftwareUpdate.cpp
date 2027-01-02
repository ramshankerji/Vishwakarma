// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// Release / install / launcher / update machinery for Mission Vishwakarma applications
// (Jantar and Mantar; v2 Chrome-style launcher + flat version folders).
// Design: website/content/software/release.md
//
// This single file is compiled into four lightweight binaries (all link only Win32 + wolfSSL):
// 1. Jantar.exe       (JantarLauncher.vcxproj, default)
// 2. JantarSetup.exe  (JantarSetup.vcxproj, VISHWAKARMA_INSTALLER)
// 3. Mantar.exe       (MantarLauncher.vcxproj, VISHWAKARMA_APP_MANTAR)
// 4. MantarSetup.exe  (MantarSetup.vcxproj, VISHWAKARMA_INSTALLER + VISHWAKARMA_APP_MANTAR)

#include "LauncherHostApi.h"

#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <knownfolders.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <wolfssl/options.h>
#include <wolfssl/wolfcrypt/wc_port.h>
#include <wolfssl/wolfcrypt/ed448.h>
#include <wolfssl/wolfcrypt/sha256.h>
#include <wolfssl/wolfcrypt/asn_public.h>

#include <winhttp.h>
#pragma comment(lib, "Winhttp.lib")
#pragma comment(lib, "Advapi32.lib")

namespace fs = std::filesystem;

// ------------------------------------------------------------------ App-specific constants
static const wchar_t* kCompanyFolder = L"MissionVishwakarma";

#ifdef VISHWAKARMA_APP_MANTAR
static const char*    kAppNameA             = "Mantar";
static const wchar_t* kAppNameW             = L"Mantar";
static const wchar_t* kAppDisplayNameW      = L"Mantar (Mission Vishwakarma)";
static const wchar_t* kSetupTitleW          = L"Mantar Setup";
static const wchar_t* kSetupLicenseTitleW   = L"Mantar Setup - License & Privacy Notice";
static const wchar_t* kUninstallTitleW      = L"Mantar Uninstall";
static const wchar_t* kAppExeName           = L"Mantar.exe";
static const wchar_t* kAppExeNew            = L"Mantar.exe.new";
static const wchar_t* kAppExeOld            = L"Mantar.exe.old";
static const wchar_t* kCoreDllName          = L"MantarCore.dll";
static const wchar_t* kWorkerExeName        = nullptr; // No extension worker for Mantar yet.
static const wchar_t* kReleaseJsonName      = L"Mantar_release_details.json";
static const wchar_t* kReleaseSigName       = L"Mantar_release_details.json.sig";
static const wchar_t* kScheduledTaskName    = L"MantarUpgrade";
static const wchar_t* kShortcutName         = L"Mantar.lnk";
static const wchar_t* kShortcutDesc         = L"Mantar by Mission Vishwakarma";
static const wchar_t* kUninstallRegSubKey   = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MissionVishwakarma_Mantar";
static const wchar_t* kUpdaterLockName      = L"Local\\MissionVishwakarmaMantarUpdaterLock";
static const wchar_t* kInstallerLockGlobal  = L"Global\\MissionVishwakarmaMantarInstallerLock";
static const wchar_t* kInstallerLockLocal   = L"Local\\MissionVishwakarmaMantarInstallerLock";
static const wchar_t* kStableManifestUrl    =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/stable/Mantar_release_details.json";
static const wchar_t* kStableManifestSigUrl =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/stable/Mantar_release_details.json.sig";
static const wchar_t* kBetaManifestUrl      =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/nightly/Mantar_release_details.json";
static const wchar_t* kBetaManifestSigUrl   =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/nightly/Mantar_release_details.json.sig";
#else
static const char*    kAppNameA             = "Jantar";
static const wchar_t* kAppNameW             = L"Jantar";
static const wchar_t* kAppDisplayNameW      = L"Jantar (Mission Vishwakarma)";
static const wchar_t* kSetupTitleW          = L"Jantar Setup";
static const wchar_t* kSetupLicenseTitleW   = L"Jantar Setup - License & Privacy Notice";
static const wchar_t* kUninstallTitleW      = L"Jantar Uninstall";
static const wchar_t* kAppExeName           = L"Jantar.exe";
static const wchar_t* kAppExeNew            = L"Jantar.exe.new";
static const wchar_t* kAppExeOld            = L"Jantar.exe.old";
static const wchar_t* kCoreDllName          = L"JantarCore.dll";
static const wchar_t* kWorkerExeName        = L"JantarExtension.exe";
static const wchar_t* kReleaseJsonName      = L"Jantar_release_details.json";
static const wchar_t* kReleaseSigName       = L"Jantar_release_details.json.sig";
static const wchar_t* kScheduledTaskName    = L"JantarUpgrade";
static const wchar_t* kShortcutName         = L"Jantar.lnk";
static const wchar_t* kShortcutDesc         = L"Jantar by Mission Vishwakarma - CAD / CAM / Engineering";
static const wchar_t* kUninstallRegSubKey   = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MissionVishwakarma_Jantar";
static const wchar_t* kUpdaterLockName      = L"Local\\MissionVishwakarmaJantarUpdaterLock";
static const wchar_t* kInstallerLockGlobal  = L"Global\\MissionVishwakarmaJantarInstallerLock";
static const wchar_t* kInstallerLockLocal   = L"Local\\MissionVishwakarmaJantarInstallerLock";
static const wchar_t* kStableManifestUrl    =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/stable/Jantar_release_details.json";
static const wchar_t* kStableManifestSigUrl =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/stable/Jantar_release_details.json.sig";
static const wchar_t* kBetaManifestUrl      =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/nightly/Jantar_release_details.json";
static const wchar_t* kBetaManifestSigUrl   =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/nightly/Jantar_release_details.json.sig";
#endif

static const char* kChannelStable = "Stable";
static const char* kChannelBetaTest = "BetaTest";
static constexpr size_t kMaxRetainedFoldersPerChannel = 2;
static constexpr int kMaxConsecutiveFailedLaunches = 2;

// Ed448 public key matching offline ManifestSigner-02.key (signingKeyId ManifestSigner-02).
static const char* kManifestPublicKeyPem =
    "-----BEGIN PUBLIC KEY-----\n"
    "MEMwBQYDK2VxAzoAmXzXhTor0q722aNXv+eFtiSDhFRzxwFKfVAwsLfulj+hbUUz\n"
    "zjveCEJB9oXRSjxDWmNXDqBeexYA\n"
    "-----END PUBLIC KEY-----\n";

// Resource IDs inside JantarSetup.exe / MantarSetup.exe. Must match VishwakarmaSetup.rc / MantarSetup.rc.
#define IDR_VW_LAUNCHER_EXE 201
#define IDR_VW_PAYLOAD_ZIP  202
#define IDR_VW_EULA_MD      203
#define IDR_VW_PRIVACY_MD   204
#define IDR_VW_AGPL_MD      205

// ------------------------------------------------------------------ Small helpers
static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static fs::path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    fs::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) result = p;
    if (p) CoTaskMemFree(p);
    return result;
}

// Per-app updater state and install dirs under MissionVishwakarma\<App> so Jantar and Mantar
// stay completely isolated (folder tags, updates, and uninstall never collide), while sharing
// %LOCALAPPDATA%\MissionVishwakarma\Credentials\InstallationKey.pem and ImprovementStatistics.db.
static fs::path SharedDataDir() { return KnownFolder(FOLDERID_LocalAppData) / kCompanyFolder; }
static fs::path DataDir() { return SharedDataDir() / kAppNameW; }
static fs::path StagingDir() { return DataDir() / L"Updates"; }
static fs::path UpdateStatePath() { return DataDir() / L"UpdateState.json"; }
static fs::path PerUserInstallDir() { return KnownFolder(FOLDERID_LocalAppData) / L"Programs" / kCompanyFolder / kAppNameW; }
static fs::path AllUsersInstallDir() { return KnownFolder(FOLDERID_ProgramFiles) / kCompanyFolder / kAppNameW; }

static bool SameDirectory(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    if (fs::equivalent(a, b, ec) && !ec) return true;
    std::wstring sa = a.lexically_normal().wstring();
    std::wstring sb = b.lexically_normal().wstring();
    while (!sa.empty() && (sa.back() == L'\\' || sa.back() == L'/')) sa.pop_back();
    while (!sb.empty() && (sb.back() == L'\\' || sb.back() == L'/')) sb.pop_back();
    return !sa.empty() && _wcsicmp(sa.c_str(), sb.c_str()) == 0;
}

static bool HasOtherInstalledApps(const fs::path& uninstallingDir) {
    const fs::path roots[2] = {
        KnownFolder(FOLDERID_LocalAppData) / L"Programs" / kCompanyFolder,
        KnownFolder(FOLDERID_ProgramFiles) / kCompanyFolder,
    };
    std::error_code ec;
    for (const fs::path& root : roots) {
        if (root.empty() || !fs::exists(root, ec) || !fs::is_directory(root, ec)) continue;
        for (const auto& entry : fs::directory_iterator(root, ec)) {
            if (ec) break;
            if (!entry.is_directory(ec)) continue;
            if (SameDirectory(entry.path(), uninstallingDir)) continue;
            if (!fs::is_empty(entry.path(), ec)) return true;
        }
    }
    return false;
}

static fs::path CurrentExePath() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf);
}

static fs::path CurrentExeDir() {
    return CurrentExePath().parent_path();
}

static bool ReadFileBytes(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

static bool WriteFileBytes(const fs::path& p, const void* data, size_t size) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write((const char*)data, (std::streamsize)size);
    return f.good();
}

static bool WriteFileAtomic(const fs::path& p, const void* data, size_t size) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += L".tmp";
    if (!WriteFileBytes(tmp, data, size)) {
        fs::remove(tmp, ec);
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

static fs::path System32Path(const wchar_t* exeName) {
    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    return fs::path(sysDir) / exeName;
}

static bool LaunchProcess(const fs::path& exe, const std::wstring& args) {
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    if (!args.empty()) cmd += L" " + args;
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        exe.parent_path().c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static int RunProcessHidden(const fs::path& exe, const std::wstring& cmdLine, DWORD timeoutMs) {
    std::wstring cmd = cmdLine;
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
    DWORD code = (DWORD)-1;
    if (WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_OBJECT_0)
        GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

// Extracts a zip file on disk into destDir using Windows' built-in bsdtar (System32\tar.exe).
static bool ExtractZipFileToDir(const fs::path& zipPath, const fs::path& destDir, std::wstring& error) {
    std::error_code ec;
    fs::create_directories(destDir, ec);
    fs::path tarExe = System32Path(L"tar.exe");
    std::wstring cmd = L"\"" + tarExe.wstring() + L"\" -xf \"" + zipPath.wstring() +
                       L"\" -C \"" + destDir.wstring() + L"\"";
    int code = RunProcessHidden(tarExe, cmd, 120000);
    if (code != 0) {
        error = L"Could not extract payload archive (tar.exe failed).";
        return false;
    }
    return true;
}

// ------------------------------------------------------------------ Crypto (wolfSSL, static)
static std::string Sha256HexOfHandle(HANDLE fileHandle) {
    static bool s_wcInited = (wolfCrypt_Init() == 0);
    if (!s_wcInited || fileHandle == INVALID_HANDLE_VALUE) return "";
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(fileHandle, zero, nullptr, FILE_BEGIN)) return "";
    wc_Sha256 sha{};
    if (wc_InitSha256(&sha) != 0) return "";
    std::string result;
    bool ok = true;
    byte buf[65536];
    DWORD read = 0;
    while (ReadFile(fileHandle, buf, sizeof(buf), &read, nullptr) && read > 0) {
        if (wc_Sha256Update(&sha, buf, (word32)read) != 0) {
            ok = false;
            break;
        }
    }
    byte digest[WC_SHA256_DIGEST_SIZE]{};
    if (ok && wc_Sha256Final(&sha, digest) == 0) {
        char hex[2 * WC_SHA256_DIGEST_SIZE + 1];
        for (size_t i = 0; i < WC_SHA256_DIGEST_SIZE; i++)
            snprintf(hex + 2 * i, 3, "%02x", digest[i]);
        result.assign(hex, 2 * WC_SHA256_DIGEST_SIZE);
    }
    wc_Sha256Free(&sha);
    return result;
}

static std::string Sha256HexOfFile(const fs::path& p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return "";
    std::string hex = Sha256HexOfHandle(h);
    CloseHandle(h);
    return hex;
}

static bool VerifyManifestSignature(const std::string& manifest, const std::string& signature) {
    static bool s_wcInited = (wolfCrypt_Init() == 0);
    if (!s_wcInited) return false;
    if (signature.size() != ED448_SIG_SIZE) return false;
    byte der[256]{};
    int derLen = wc_PubKeyPemToDer((const unsigned char*)kManifestPublicKeyPem,
                                   (int)strlen(kManifestPublicKeyPem), der, (int)sizeof(der));
    if (derLen <= 0) return false;

    ed448_key key{};
    if (wc_ed448_init(&key) != 0) return false;
    bool ok = false;
    word32 idx = 0;
    if (wc_Ed448PublicKeyDecode(der, &idx, &key, (word32)derLen) == 0) {
        int verified = 0;
        // Pure RFC 8032 Ed448 (empty context): verify over the exact manifest bytes.
        if (wc_ed448_verify_msg((const byte*)signature.data(), (word32)signature.size(),
                                (const byte*)manifest.data(), (word32)manifest.size(),
                                &verified, &key, nullptr, 0) == 0) {
            ok = (verified == 1);
        }
    }
    wc_ed448_free(&key);
    return ok;
}

// ------------------------------------------------------------------ Structured JSON helpers
static size_t SkipJsonWhitespace(const std::string& s, size_t pos) {
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n'))
        pos++;
    return pos;
}

static size_t FindTopLevelKeyValuePos(const std::string& obj, const std::string& key) {
    size_t i = SkipJsonWhitespace(obj, 0);
    if (i >= obj.size() || obj[i] != '{') return std::string::npos;
    i++;
    int depth = 1;
    bool inString = false;
    while (i < obj.size()) {
        char c = obj[i];
        if (inString) {
            if (c == '\\' && i + 1 < obj.size()) { i += 2; continue; }
            if (c == '"') inString = false;
            i++;
            continue;
        }
        if (c == '"') {
            if (depth == 1) {
                size_t start = i + 1;
                size_t j = start;
                while (j < obj.size()) {
                    if (obj[j] == '\\' && j + 1 < obj.size()) { j += 2; continue; }
                    if (obj[j] == '"') break;
                    j++;
                }
                if (j >= obj.size()) return std::string::npos;
                std::string foundKey = obj.substr(start, j - start);
                size_t afterQuote = SkipJsonWhitespace(obj, j + 1);
                if (afterQuote < obj.size() && obj[afterQuote] == ':') {
                    size_t valPos = SkipJsonWhitespace(obj, afterQuote + 1);
                    if (foundKey == key) return valPos;
                    i = valPos;
                    continue;
                }
                i = j + 1;
                continue;
            }
            inString = true;
            i++;
            continue;
        }
        if (c == '{' || c == '[') depth++;
        else if (c == '}' || c == ']') {
            depth--;
            if (depth <= 0) break;
        }
        i++;
    }
    return std::string::npos;
}

static std::string JsonString(const std::string& obj, const std::string& key) {
    size_t pos = FindTopLevelKeyValuePos(obj, key);
    if (pos == std::string::npos || pos >= obj.size() || obj[pos] != '"') return "";
    std::string out;
    size_t i = pos + 1;
    while (i < obj.size()) {
        char c = obj[i];
        if (c == '\\' && i + 1 < obj.size()) {
            out.push_back(obj[i + 1]);
            i += 2;
            continue;
        }
        if (c == '"') return out;
        out.push_back(c);
        i++;
    }
    return "";
}

static long long JsonInt(const std::string& obj, const std::string& key, long long fallback = -1) {
    size_t pos = FindTopLevelKeyValuePos(obj, key);
    if (pos == std::string::npos || pos >= obj.size()) return fallback;
    if (!isdigit((unsigned char)obj[pos]) && obj[pos] != '-') return fallback;
    char* endPtr = nullptr;
    long long v = _strtoi64(obj.c_str() + pos, &endPtr, 10);
    return (endPtr != obj.c_str() + pos) ? v : fallback;
}

static std::string ExtractBracedBlock(const std::string& obj, const std::string& key) {
    size_t pos = FindTopLevelKeyValuePos(obj, key);
    if (pos == std::string::npos || pos >= obj.size() || obj[pos] != '{') return "";
    int depth = 0;
    bool inString = false;
    for (size_t i = pos; i < obj.size(); ++i) {
        char c = obj[i];
        if (inString) {
            if (c == '\\' && i + 1 < obj.size()) { ++i; continue; }
            if (c == '"') inString = false;
            continue;
        }
        if (c == '"') inString = true;
        else if (c == '{') depth++;
        else if (c == '}') {
            depth--;
            if (depth == 0) return obj.substr(pos, i - pos + 1);
        }
    }
    return "";
}

static std::vector<std::string> ExtractArrayObjects(const std::string& obj, const std::string& arrayKey) {
    std::vector<std::string> items;
    size_t pos = FindTopLevelKeyValuePos(obj, arrayKey);
    if (pos == std::string::npos || pos >= obj.size() || obj[pos] != '[') return items;
    int arrDepth = 0;
    int objDepth = 0;
    size_t objStart = std::string::npos;
    bool inString = false;
    for (size_t i = pos; i < obj.size(); ++i) {
        char c = obj[i];
        if (inString) {
            if (c == '\\' && i + 1 < obj.size()) { ++i; continue; }
            if (c == '"') inString = false;
            continue;
        }
        if (c == '"') { inString = true; continue; }
        if (c == '[') { arrDepth++; continue; }
        if (c == ']') {
            arrDepth--;
            if (arrDepth == 0) break;
            continue;
        }
        if (arrDepth == 1 && c == '{') {
            if (objDepth == 0) objStart = i;
            objDepth++;
        } else if (arrDepth >= 1 && objDepth > 0 && c == '{') {
            objDepth++;
        } else if (objDepth > 0 && c == '}') {
            objDepth--;
            if (objDepth == 0 && objStart != std::string::npos) {
                items.push_back(obj.substr(objStart, i - objStart + 1));
                objStart = std::string::npos;
            }
        }
    }
    return items;
}

static bool IsVersionBlocked(const std::string& manifest, long long version) {
    size_t pos = FindTopLevelKeyValuePos(manifest, "blockedVersions");
    if (pos == std::string::npos || pos >= manifest.size() || manifest[pos] != '[') return false;
    size_t close = manifest.find(']', pos);
    if (close == std::string::npos) return false;
    std::string list = manifest.substr(pos + 1, close - pos - 1);
    const char* p = list.c_str();
    while (*p) {
        if (isdigit((unsigned char)*p)) {
            char* next = nullptr;
            if (_strtoi64(p, &next, 10) == version) return true;
            p = next;
        } else p++;
    }
    return false;
}

static long long ParseIso8601Utc(const std::string& s) {
    int y, mo, d, h, mi, se;
    if (sscanf_s(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6) return 0;
    tm t{};
    t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d;
    t.tm_hour = h; t.tm_min = mi; t.tm_sec = se;
    return _mkgmtime64(&t);
}

// ------------------------------------------------------------------ Validation helpers
static bool IsLowerHex(const std::string& s, size_t exactLen) {
    if (s.size() != exactLen) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static bool IsValidChannel(const std::string& ch) {
    return ch == kChannelStable || ch == kChannelBetaTest;
}

// Strict folder name syntax: YYYYMMDD.<Channel>.<8-char-lower-hex>
static bool IsValidFolderTagForChannel(const std::string& tag, const std::string& channel) {
    if (!IsValidChannel(channel)) return false;
    const size_t expectedLen = 8 + 1 + channel.size() + 1 + 8;
    if (tag.size() != expectedLen) return false;
    for (size_t i = 0; i < 8; ++i) {
        if (tag[i] < '0' || tag[i] > '9') return false;
    }
    if (tag[8] != '.') return false;
    if (tag.compare(9, channel.size(), channel) != 0) return false;
    if (tag[9 + channel.size()] != '.') return false;
    return IsLowerHex(tag.substr(10 + channel.size()), 8);
}

// ------------------------------------------------------------------ Manifest v2 model
struct ManifestRelease {
    std::string channel;
    long long version = 0;
    long long minUpdateFromVersion = 1;
    long long minLauncherVersion = 1;
    std::string folderTag;
    std::string packageKind;
    std::string fileName;
    std::string url;
    long long size = 0;
    std::string sha256;
    std::string coreDllSha256;
    std::string workerExeSha256;
};

struct ManifestLauncher {
    bool present = false;
    long long version = 0;
    std::string fileName;
    std::string url;
    long long size = 0;
    std::string sha256;
};

struct ParsedManifest {
    std::string manifestSequence;
    long long validUntil = 0;
    long long minimumAllowedVersion = 1;
    ManifestRelease release;
    ManifestLauncher launcher;
};

static bool ParseSignedManifest(const std::string& manifestBytes, const std::string& sigBytes,
                                const std::string& requestedChannel, bool requireUnexpired,
                                bool requireSignature, ParsedManifest& out) {
    if (!IsValidChannel(requestedChannel)) return false;
    if (requireSignature && !VerifyManifestSignature(manifestBytes, sigBytes)) return false;

    if (JsonInt(manifestBytes, "schemaVersion", 0) != 2) return false;
    if (JsonString(manifestBytes, "appId") != "MissionVishwakarma") return false;
    if (requireSignature) {
        if (JsonString(manifestBytes, "signatureScheme") != "Ed448") return false;
        if (JsonString(manifestBytes, "signingKeyId") != "ManifestSigner-02") return false;
    }

    out = ParsedManifest{};
    out.manifestSequence = JsonString(manifestBytes, "manifestSequence");
    if (out.manifestSequence.empty()) return false;

    out.validUntil = ParseIso8601Utc(JsonString(manifestBytes, "validUntil"));
    if (requireUnexpired) {
        long long now = _time64(nullptr);
        if (out.validUntil == 0 || now > out.validUntil) return false;
    }
    out.minimumAllowedVersion = JsonInt(manifestBytes, "minimumAllowedVersion", 1);

    // Persistent launcher metadata block (for rare self-updates, even across multi-month gaps).
    std::string launcherObj = ExtractBracedBlock(manifestBytes, "launcher");
    if (!launcherObj.empty()) {
        ManifestLauncher ml;
        ml.version = JsonInt(launcherObj, "version", 0);
        ml.fileName = JsonString(launcherObj, "fileName");
        ml.url = JsonString(launcherObj, "url");
        ml.size = JsonInt(launcherObj, "size", 0);
        ml.sha256 = JsonString(launcherObj, "sha256");
        if (ml.version > 0 && !ml.fileName.empty() && !ml.url.empty() &&
            ml.size > 0 && IsLowerHex(ml.sha256, 64)) {
            ml.present = true;
            out.launcher = ml;
        }
    }

    bool foundRelease = false;
    for (const std::string& relObj : ExtractArrayObjects(manifestBytes, "releases")) {
        if (JsonString(relObj, "name") != kAppNameA) continue; // Strict Jantar / Mantar isolation.
        if (JsonString(relObj, "platform") != "windows") continue;
        if (JsonString(relObj, "instructionSet") != "x64") continue;
        if (JsonString(relObj, "channel") != requestedChannel) continue;

        ManifestRelease r;
        r.channel = requestedChannel;
        r.version = JsonInt(relObj, "version", 0);
        r.minUpdateFromVersion = JsonInt(relObj, "minUpdateFromVersion", 1);
        r.minLauncherVersion = JsonInt(relObj, "minLauncherVersion", 1);
        r.folderTag = JsonString(relObj, "folderTag");
        r.packageKind = JsonString(relObj, "packageKind");
        r.fileName = JsonString(relObj, "fileName");
        r.url = JsonString(relObj, "url");
        r.size = JsonInt(relObj, "size", 0);
        r.sha256 = JsonString(relObj, "sha256");
        r.coreDllSha256 = JsonString(relObj, "coreDllSha256");
        r.workerExeSha256 = JsonString(relObj, "workerExeSha256");

        if (r.version <= 0) continue;
        if (!IsValidFolderTagForChannel(r.folderTag, requestedChannel)) continue;
        if (r.packageKind != "version-payload-zip") continue;
        if (!IsLowerHex(r.coreDllSha256, 64)) continue;
        if (kWorkerExeName && !IsLowerHex(r.workerExeSha256, 64)) continue;

        out.release = std::move(r);
        foundRelease = true;
        break;
    }
    return foundRelease;
}

// ------------------------------------------------------------------ Per-channel UpdateState.json (v2)
struct ChannelState {
    std::string lastAcceptedManifestSequence;
    long long lastInstalledVersion = 0;
    long long lastSuccessfulLaunchVersion = 0;
    long long lastRejectedBadVersion = 0;
    long long pendingLaunchVersion = 0;
    long long pendingLaunchAttempts = 0;
};

struct UpdateState {
    std::string activeChannel = kChannelStable;
    ChannelState stable;
    ChannelState betaTest;

    ChannelState& ForChannel(const std::string& ch) {
        return (ch == kChannelBetaTest) ? betaTest : stable;
    }
    const ChannelState& ForChannel(const std::string& ch) const {
        return (ch == kChannelBetaTest) ? betaTest : stable;
    }
};

static void ParseChannelState(const std::string& obj, ChannelState& cs) {
    if (obj.empty()) return;
    cs.lastAcceptedManifestSequence = JsonString(obj, "lastAcceptedManifestSequence");
    cs.lastInstalledVersion = JsonInt(obj, "lastInstalledVersion", 0);
    cs.lastSuccessfulLaunchVersion = JsonInt(obj, "lastSuccessfulLaunchVersion", 0);
    cs.lastRejectedBadVersion = JsonInt(obj, "lastRejectedBadVersion", 0);
    cs.pendingLaunchVersion = JsonInt(obj, "pendingLaunchVersion", 0);
    cs.pendingLaunchAttempts = JsonInt(obj, "pendingLaunchAttempts", 0);
}

static UpdateState LoadUpdateState() {
    UpdateState s;
    std::string json;
    if (!ReadFileBytes(UpdateStatePath(), json)) return s;
    if (JsonInt(json, "schemaVersion", 0) != 2) return s;

    std::string ch = JsonString(json, "activeChannel");
    if (IsValidChannel(ch)) s.activeChannel = ch;
    std::string channelsObj = ExtractBracedBlock(json, "channels");
    if (!channelsObj.empty()) {
        ParseChannelState(ExtractBracedBlock(channelsObj, kChannelStable), s.stable);
        ParseChannelState(ExtractBracedBlock(channelsObj, kChannelBetaTest), s.betaTest);
    }
    return s;
}

static void SaveUpdateState(const UpdateState& s) {
    char buf[2048];
    int n = snprintf(buf, sizeof(buf),
        "{\n"
        "  \"schemaVersion\": 2,\n"
        "  \"activeChannel\": \"%s\",\n"
        "  \"channels\": {\n"
        "    \"Stable\": {\n"
        "      \"lastAcceptedManifestSequence\": \"%s\",\n"
        "      \"lastInstalledVersion\": %lld,\n"
        "      \"lastSuccessfulLaunchVersion\": %lld,\n"
        "      \"lastRejectedBadVersion\": %lld,\n"
        "      \"pendingLaunchVersion\": %lld,\n"
        "      \"pendingLaunchAttempts\": %lld\n"
        "    },\n"
        "    \"BetaTest\": {\n"
        "      \"lastAcceptedManifestSequence\": \"%s\",\n"
        "      \"lastInstalledVersion\": %lld,\n"
        "      \"lastSuccessfulLaunchVersion\": %lld,\n"
        "      \"lastRejectedBadVersion\": %lld,\n"
        "      \"pendingLaunchVersion\": %lld,\n"
        "      \"pendingLaunchAttempts\": %lld\n"
        "    }\n"
        "  }\n"
        "}\n",
        IsValidChannel(s.activeChannel) ? s.activeChannel.c_str() : kChannelStable,
        s.stable.lastAcceptedManifestSequence.c_str(),
        s.stable.lastInstalledVersion,
        s.stable.lastSuccessfulLaunchVersion,
        s.stable.lastRejectedBadVersion,
        s.stable.pendingLaunchVersion,
        s.stable.pendingLaunchAttempts,
        s.betaTest.lastAcceptedManifestSequence.c_str(),
        s.betaTest.lastInstalledVersion,
        s.betaTest.lastSuccessfulLaunchVersion,
        s.betaTest.lastRejectedBadVersion,
        s.betaTest.pendingLaunchVersion,
        s.betaTest.pendingLaunchAttempts);
    if (n > 0 && (size_t)n < sizeof(buf)) {
        WriteFileAtomic(UpdateStatePath(), buf, (size_t)n);
    }
}

// ------------------------------------------------------------------ Version folder discovery & retention
struct VerifiedFolderCandidate {
    fs::path dir;
    std::string folderTag;
    ParsedManifest parsed;
};

static bool VerifyInstalledFolderManifest(const fs::path& folderDir, const std::string& channel,
                                          bool requireSignature, ParsedManifest& out) {
    std::string folderTag = WideToUtf8(folderDir.filename().wstring());
    if (!IsValidFolderTagForChannel(folderTag, channel)) return false;

    std::string manifestBytes, sigBytes;
    if (!ReadFileBytes(folderDir / kReleaseJsonName, manifestBytes)) return false;
    if (requireSignature && !ReadFileBytes(folderDir / kReleaseSigName, sigBytes)) return false;

    // Local launches do NOT enforce validUntil expiry so offline users are never locked out.
    if (!ParseSignedManifest(manifestBytes, sigBytes, channel, false /*requireUnexpired*/,
                             requireSignature, out)) {
        return false;
    }
    if (out.release.folderTag != folderTag) return false;
    if (out.release.minLauncherVersion > (long long)VW_LAUNCHER_VERSION) return false;
    if (IsVersionBlocked(manifestBytes, out.release.version)) return false;
    return true;
}

static std::vector<VerifiedFolderCandidate> DiscoverVerifiedFolders(
    const fs::path& installDir, const std::string& channel, long long rejectedBadVersion) {
    std::vector<VerifiedFolderCandidate> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(installDir, ec)) {
        if (!entry.is_directory(ec)) continue;
        std::string name = WideToUtf8(entry.path().filename().wstring());
        if (!IsValidFolderTagForChannel(name, channel)) continue;

        ParsedManifest parsed;
        if (!VerifyInstalledFolderManifest(entry.path(), channel, true /*requireSignature*/, parsed))
            continue;
        if (rejectedBadVersion > 0 && parsed.release.version == rejectedBadVersion)
            continue;
        out.push_back(VerifiedFolderCandidate{ entry.path(), name, std::move(parsed) });
    }
    std::sort(out.begin(), out.end(), [](const VerifiedFolderCandidate& a, const VerifiedFolderCandidate& b) {
        if (a.parsed.release.version != b.parsed.release.version)
            return a.parsed.release.version > b.parsed.release.version;
        return a.parsed.manifestSequence > b.parsed.manifestSequence;
    });
    return out;
}

static void PruneChannelFolders(const fs::path& installDir, const std::string& channel,
                                const std::string& keepFolderTag) {
    struct EntryInfo {
        fs::path dir;
        std::string tag;
        bool valid = false;
        long long version = 0;
        std::string sequence;
    };
    std::vector<EntryInfo> entries;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(installDir, ec)) {
        if (!entry.is_directory(ec)) continue;
        std::string name = WideToUtf8(entry.path().filename().wstring());
        if (!IsValidFolderTagForChannel(name, channel)) continue;
        EntryInfo info;
        info.dir = entry.path();
        info.tag = name;
        ParsedManifest parsed;
        if (VerifyInstalledFolderManifest(entry.path(), channel, true, parsed)) {
            info.valid = true;
            info.version = parsed.release.version;
            info.sequence = parsed.manifestSequence;
        }
        entries.push_back(std::move(info));
    }

    if (entries.size() <= kMaxRetainedFoldersPerChannel) return;

    std::sort(entries.begin(), entries.end(), [&](const EntryInfo& a, const EntryInfo& b) {
        const bool aPinned = (!keepFolderTag.empty() && a.tag == keepFolderTag);
        const bool bPinned = (!keepFolderTag.empty() && b.tag == keepFolderTag);
        if (aPinned != bPinned) return aPinned;
        if (a.valid != b.valid) return a.valid;
        if (a.version != b.version) return a.version > b.version;
        return a.sequence > b.sequence;
    });

    for (size_t i = kMaxRetainedFoldersPerChannel; i < entries.size(); ++i) {
        fs::remove_all(entries[i].dir, ec);
    }
}

// ------------------------------------------------------------------ Shared HTTPS download & online update
static std::mutex g_stateMutex;

struct DownloadControl {
    std::atomic<bool>* cancel = nullptr;
    void (*onProgress)(uint64_t bytesReadSoFar, void* ctx) = nullptr;
    void* ctx = nullptr;
};

struct OnlineUpdateProgress {
    std::atomic<bool>* cancel = nullptr;
    void (*onPhase)(const wchar_t* status, const wchar_t* detail, bool indeterminate,
                    bool showImmediately, bool allowCancel, void* ctx) = nullptr;
    void (*onDownloadProgress)(uint64_t downloaded, uint64_t total, void* ctx) = nullptr;
    void* ctx = nullptr;
};

struct OnlineUpdateResult {
    bool launcherUpdated = false;
    bool payloadUpdated = false;
    bool stageReadyForRestart = false;
    long long installedVersion = 0;
};

static bool IsCancelled(const std::atomic<bool>* cancel) {
    return cancel && cancel->load(std::memory_order_relaxed);
}

static bool ResolveSystemProxy(HINTERNET session, const std::wstring& url, WINHTTP_PROXY_INFO& info) {
    ZeroMemory(&info, sizeof(info));
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie{};
    if (!WinHttpGetIEProxyConfigForCurrentUser(&ie)) return false;

    bool resolved = false;
    if (ie.fAutoDetect || ie.lpszAutoConfigUrl) {
        WINHTTP_AUTOPROXY_OPTIONS opt{};
        opt.dwFlags = (ie.lpszAutoConfigUrl ? WINHTTP_AUTOPROXY_CONFIG_URL : 0) |
                      (ie.fAutoDetect ? WINHTTP_AUTOPROXY_AUTO_DETECT : 0);
        opt.dwAutoDetectFlags = ie.fAutoDetect
            ? (WINHTTP_AUTO_DETECT_TYPE_DHCP | WINHTTP_AUTO_DETECT_TYPE_DNS_A) : 0;
        opt.lpszAutoConfigUrl = ie.lpszAutoConfigUrl;
        opt.fAutoLogonIfChallenged = TRUE;
        if (WinHttpGetProxyForUrl(session, url.c_str(), &opt, &info)) resolved = true;
    }
    if (!resolved && ie.lpszProxy) {
        auto dup = [](LPWSTR s) -> LPWSTR {
            if (!s) return nullptr;
            size_t n = (wcslen(s) + 1) * sizeof(wchar_t);
            LPWSTR d = (LPWSTR)GlobalAlloc(GPTR, n);
            if (d) memcpy(d, s, n);
            return d;
        };
        info.dwAccessType = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
        info.lpszProxy = dup(ie.lpszProxy);
        info.lpszProxyBypass = dup(ie.lpszProxyBypass);
        resolved = info.lpszProxy != nullptr;
    }
    if (ie.lpszAutoConfigUrl) GlobalFree(ie.lpszAutoConfigUrl);
    if (ie.lpszProxy) GlobalFree(ie.lpszProxy);
    if (ie.lpszProxyBypass) GlobalFree(ie.lpszProxyBypass);
    return resolved;
}

static bool HttpGet(const std::wstring& url, std::string& out, const fs::path* toFile,
                    const DownloadControl* dl = nullptr) {
    out.clear();
    if (dl && IsCancelled(dl->cancel)) return false;

    URL_COMPONENTS uc{ sizeof(uc) };
    wchar_t host[256]{}, path[2048]{};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2047;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;

    bool ok = false;
    HINTERNET session = WinHttpOpen(L"VishwakarmaUpdater/2", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session) {
        // Short connect timeout so offline / firewalled installs fail fast instead of hanging.
        if (toFile) WinHttpSetTimeouts(session, 5000, 5000, 15000, 30000);
        else        WinHttpSetTimeouts(session, 5000, 5000, 10000, 10000);
    }
    HINTERNET connect = session ? WinHttpConnect(session, host, uc.nPort, 0) : nullptr;
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", path, nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0)
                                : nullptr;
    if (request) {
        WINHTTP_PROXY_INFO proxyInfo{};
        if (ResolveSystemProxy(session, url, proxyInfo)) {
            WinHttpSetOption(request, WINHTTP_OPTION_PROXY, &proxyInfo, sizeof(proxyInfo));
            if (proxyInfo.lpszProxy) GlobalFree(proxyInfo.lpszProxy);
            if (proxyInfo.lpszProxyBypass) GlobalFree(proxyInfo.lpszProxyBypass);
        }
        DWORD autoLogon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_LOW;
        WinHttpSetOption(request, WINHTTP_OPTION_AUTOLOGON_POLICY, &autoLogon, sizeof(autoLogon));
    }
    if (request && !(dl && IsCancelled(dl->cancel)) &&
        WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        !(dl && IsCancelled(dl->cancel)) &&
        WinHttpReceiveResponse(request, nullptr)) {
        DWORD status = 0, statusSize = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            std::ofstream file;
            if (toFile) {
                file.open(*toFile, std::ios::binary | std::ios::trunc);
                if (!file) status = 0;
            }
            std::vector<char> buf(32768);
            uint64_t totalRead = 0;
            ok = (status == 200);
            while (ok) {
                if (dl && IsCancelled(dl->cancel)) { ok = false; break; }
                DWORD read = 0;
                if (!WinHttpReadData(request, buf.data(), (DWORD)buf.size(), &read)) {
                    ok = false;
                    break;
                }
                if (read == 0) break;
                if (toFile) {
                    file.write(buf.data(), read);
                    ok = file.good();
                } else {
                    out.append(buf.data(), read);
                }
                totalRead += read;
                if (ok && dl && dl->onProgress) dl->onProgress(totalRead, dl->ctx);
            }
            if (toFile && file.is_open()) {
                file.flush();
                if (!file.good()) ok = false;
                file.close();
            }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    return ok;
}

static bool TrySelfUpdateLauncher(const fs::path& installDir, const ManifestLauncher& ml,
                                  long long currentLauncherVersion,
                                  const DownloadControl* dl = nullptr) {
    if (!ml.present || ml.version <= currentLauncherVersion) return false;

    std::error_code ec;
    fs::path exe = installDir / kAppExeName;
    fs::path exeNew = installDir / kAppExeNew;
    fs::path exeOld = installDir / kAppExeOld;

    // Already swapped onto disk during an earlier background tick of this same running session.
    if (Sha256HexOfFile(exe) == ml.sha256) return true;

    // Download directly to same volume so MoveFileExW is atomic; fails cleanly if dir is read-only.
    std::string unused;
    if (!HttpGet(Utf8ToWide(ml.url), unused, &exeNew, dl)) {
        fs::remove(exeNew, ec);
        return false;
    }
    if ((long long)fs::file_size(exeNew, ec) != ml.size || Sha256HexOfFile(exeNew) != ml.sha256) {
        fs::remove(exeNew, ec);
        return false;
    }
    fs::remove(exeOld, ec);
    if (!MoveFileExW(exe.c_str(), exeOld.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        fs::remove(exeNew, ec);
        return false;
    }
    if (!MoveFileExW(exeNew.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(exeOld.c_str(), exe.c_str(), 0);
        fs::remove(exeNew, ec);
        return false;
    }
    return true;
}

static void CheckAndApplyOnlineUpdate(const fs::path& installDir,
                                      long long currentLauncherVersion,
                                      long long runningVersion,
                                      const std::string& runningChannel,
                                      const std::string& runningFolderTag,
                                      const OnlineUpdateProgress* progress,
                                      OnlineUpdateResult* outResult) {
    if (outResult) *outResult = OnlineUpdateResult{};

    HANDLE mutex = CreateMutexW(nullptr, TRUE, kUpdaterLockName);
    if (!mutex) return;
    if (GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(mutex); return; }

    struct OffsetProgressCtx {
        const OnlineUpdateProgress* progress = nullptr;
        uint64_t baseBytes = 0;
        uint64_t totalBytes = 0;
    };
    auto forwardProgress = [](uint64_t bytesRead, void* rawCtx) {
        auto* c = static_cast<OffsetProgressCtx*>(rawCtx);
        if (c && c->progress && c->progress->onDownloadProgress) {
            c->progress->onDownloadProgress(c->baseBytes + bytesRead, c->totalBytes, c->progress->ctx);
        }
    };

    auto notifyPhase = [&](const wchar_t* status, const wchar_t* detail, bool indeterminate,
                           bool showImmediately, bool allowCancel) {
        if (progress && progress->onPhase) {
            progress->onPhase(status, detail, indeterminate, showImmediately, allowCancel, progress->ctx);
        }
    };

    do {
        UpdateState state;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            state = LoadUpdateState();
        }
        const std::string channel = IsValidChannel(state.activeChannel) ? state.activeChannel : kChannelStable;
        const wchar_t* manifestUrl = (channel == kChannelBetaTest) ? kBetaManifestUrl : kStableManifestUrl;
        const wchar_t* sigUrl      = (channel == kChannelBetaTest) ? kBetaManifestSigUrl : kStableManifestSigUrl;

        notifyPhase(L"Checking for latest update...", L"Connecting to update server...", true, false, true);

        DownloadControl metaDl{};
        metaDl.cancel = progress ? progress->cancel : nullptr;

        std::string manifestBytes, sigBytes;
        if (!HttpGet(manifestUrl, manifestBytes, nullptr, &metaDl)) break;
        if (!HttpGet(sigUrl, sigBytes, nullptr, &metaDl)) break;
        if (progress && IsCancelled(progress->cancel)) break;

        ParsedManifest parsed;
        if (!ParseSignedManifest(manifestBytes, sigBytes, channel, true /*requireUnexpired*/,
                                 true /*requireSignature*/, parsed)) break;

        ChannelState& chState = state.ForChannel(channel);
        if (parsed.manifestSequence < chState.lastAcceptedManifestSequence) break; // Rollback guard.

        long long highestInstalledForChannel = 0;
        for (const auto& cand : DiscoverVerifiedFolders(installDir, channel, chState.lastRejectedBadVersion)) {
            highestInstalledForChannel = (std::max)(highestInstalledForChannel, cand.parsed.release.version);
        }
        const long long baselineVersion = (runningChannel == channel)
            ? (std::max)(runningVersion, highestInstalledForChannel)
            : highestInstalledForChannel;

        const bool wantLauncherCheck = parsed.launcher.present && parsed.launcher.version > currentLauncherVersion;
        const bool needLauncherDownload = wantLauncherCheck &&
            Sha256HexOfFile(installDir / kAppExeName) != parsed.launcher.sha256;
        const long long potentialLauncherVersion = wantLauncherCheck ? parsed.launcher.version : currentLauncherVersion;

        const long long newVersion = parsed.release.version;
        const fs::path targetDir = installDir / Utf8ToWide(parsed.release.folderTag);

        std::error_code ec;
        fs::path zipPath = StagingDir() / Utf8ToWide(parsed.release.fileName);
        const bool payloadEligible =
            parsed.release.minLauncherVersion <= potentialLauncherVersion &&
            newVersion != chState.lastRejectedBadVersion &&
            !IsVersionBlocked(manifestBytes, newVersion) &&
            !(runningChannel == channel && runningVersion > 0 && runningVersion < parsed.release.minUpdateFromVersion) &&
            !(newVersion <= baselineVersion && fs::exists(targetDir, ec)) &&
            !parsed.release.url.empty() && !parsed.release.fileName.empty() &&
            parsed.release.size > 0 && IsLowerHex(parsed.release.sha256, 64);

        const bool zipReady = payloadEligible &&
            fs::exists(zipPath, ec) &&
            (long long)fs::file_size(zipPath, ec) == parsed.release.size &&
            Sha256HexOfFile(zipPath) == parsed.release.sha256;
        const bool needPayloadDownload = payloadEligible && !zipReady;

        const uint64_t totalDownloadBytes =
            (needLauncherDownload ? (uint64_t)parsed.launcher.size : 0ULL) +
            (needPayloadDownload ? (uint64_t)parsed.release.size : 0ULL);
        uint64_t completedDownloadBytes = 0;

        // Persistent launcher self-update (runs before minLauncherVersion gate).
        long long effectiveLauncherVersion = currentLauncherVersion;
        bool launcherUpdated = false;
        if (wantLauncherCheck) {
            OffsetProgressCtx opCtx{ progress, completedDownloadBytes, totalDownloadBytes };
            DownloadControl dl{};
            dl.cancel = progress ? progress->cancel : nullptr;
            if (needLauncherDownload && progress && totalDownloadBytes > 0) {
                notifyPhase(L"Downloading latest update...", L"", false, true, true);
                if (progress->onDownloadProgress)
                    progress->onDownloadProgress(completedDownloadBytes, totalDownloadBytes, progress->ctx);
                dl.onProgress = forwardProgress;
                dl.ctx = &opCtx;
            }
            if (TrySelfUpdateLauncher(installDir, parsed.launcher, currentLauncherVersion, &dl)) {
                effectiveLauncherVersion = parsed.launcher.version;
                launcherUpdated = true;
                if (outResult) outResult->launcherUpdated = true;
                if (needLauncherDownload) completedDownloadBytes += (uint64_t)parsed.launcher.size;
            }
            if (progress && IsCancelled(progress->cancel)) break;
        }
        if (parsed.release.minLauncherVersion > effectiveLauncherVersion) break;

        if (newVersion == chState.lastRejectedBadVersion) break;
        if (IsVersionBlocked(manifestBytes, newVersion)) break;

        if (runningChannel == channel && runningVersion > 0 && runningVersion < parsed.release.minUpdateFromVersion)
            break;

        if (newVersion <= baselineVersion && fs::exists(targetDir, ec)) {
            if (parsed.manifestSequence > chState.lastAcceptedManifestSequence) {
                std::lock_guard<std::mutex> lock(g_stateMutex);
                UpdateState fresh = LoadUpdateState();
                fresh.ForChannel(channel).lastAcceptedManifestSequence = parsed.manifestSequence;
                SaveUpdateState(fresh);
            }
            if ((runningChannel == channel && highestInstalledForChannel > runningVersion) ||
                (runningChannel != channel && highestInstalledForChannel > 0) || launcherUpdated) {
                if (outResult) outResult->stageReadyForRestart = true;
            }
            break;
        }

        if (parsed.release.url.empty() || parsed.release.fileName.empty() ||
            parsed.release.size <= 0 || !IsLowerHex(parsed.release.sha256, 64)) break;

        fs::create_directories(StagingDir(), ec);

        if (!zipReady) {
            OffsetProgressCtx opCtx{ progress, completedDownloadBytes, totalDownloadBytes };
            DownloadControl dl{};
            dl.cancel = progress ? progress->cancel : nullptr;
            if (progress && totalDownloadBytes > 0) {
                notifyPhase(L"Downloading latest update...", L"", false, true, true);
                if (progress->onDownloadProgress)
                    progress->onDownloadProgress(completedDownloadBytes, totalDownloadBytes, progress->ctx);
                dl.onProgress = forwardProgress;
                dl.ctx = &opCtx;
            }
            std::string unused;
            if (!HttpGet(Utf8ToWide(parsed.release.url), unused, &zipPath, &dl)) {
                fs::remove(zipPath, ec);
                break;
            }
            if ((long long)fs::file_size(zipPath, ec) != parsed.release.size ||
                Sha256HexOfFile(zipPath) != parsed.release.sha256) {
                fs::remove(zipPath, ec);
                break;
            }
            completedDownloadBytes += (uint64_t)parsed.release.size;
            if (progress && progress->onDownloadProgress && totalDownloadBytes > 0) {
                progress->onDownloadProgress(totalDownloadBytes, totalDownloadBytes, progress->ctx);
            }
        }
        if (progress && IsCancelled(progress->cancel)) break;

        notifyPhase(L"Installing latest update...", L"Verifying and extracting files...",
                    totalDownloadBytes == 0, true, false);

        fs::path stagingDir = installDir / (Utf8ToWide(parsed.release.folderTag) + L".staging");
        fs::remove_all(stagingDir, ec);
        std::wstring extractErr;
        if (!ExtractZipFileToDir(zipPath, stagingDir, extractErr)) {
            fs::remove_all(stagingDir, ec);
            break;
        }
        fs::remove(zipPath, ec);

        if (Sha256HexOfFile(stagingDir / kCoreDllName) != parsed.release.coreDllSha256) {
            fs::remove_all(stagingDir, ec);
            break;
        }
        if (kWorkerExeName && Sha256HexOfFile(stagingDir / kWorkerExeName) != parsed.release.workerExeSha256) {
            fs::remove_all(stagingDir, ec);
            break;
        }
        if (!WriteFileBytes(stagingDir / kReleaseJsonName, manifestBytes.data(), manifestBytes.size()) ||
            !WriteFileBytes(stagingDir / kReleaseSigName, sigBytes.data(), sigBytes.size())) {
            fs::remove_all(stagingDir, ec);
            break;
        }

        if (fs::exists(targetDir, ec)) {
            if (parsed.release.folderTag == runningFolderTag) {
                fs::remove_all(stagingDir, ec);
                break;
            }
            fs::remove_all(targetDir, ec);
        }
        if (!MoveFileExW(stagingDir.c_str(), targetDir.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            fs::remove_all(stagingDir, ec);
            break;
        }

        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            UpdateState fresh = LoadUpdateState();
            ChannelState& freshCh = fresh.ForChannel(channel);
            freshCh.lastAcceptedManifestSequence = parsed.manifestSequence;
            freshCh.lastInstalledVersion = newVersion;
            SaveUpdateState(fresh);
        }

        PruneChannelFolders(installDir, channel,
                            (runningChannel == channel) ? runningFolderTag : parsed.release.folderTag);

        if (outResult) {
            outResult->payloadUpdated = true;
            outResult->installedVersion = newVersion;
            if (runningVersion > 0 || runningChannel != channel) {
                outResult->stageReadyForRestart = true;
            }
        }
    } while (false);

    ReleaseMutex(mutex);
    CloseHandle(mutex);
}

#ifdef VISHWAKARMA_INSTALLER
// =================================================================================
// OFFLINE FAT INSTALLER : compiled into JantarSetup.exe and MantarSetup.exe
// =================================================================================

#include "AccountManager.h"
#include <sqlite3.h>

static void SaveTelemetryConsentToDb(bool consent, bool onlyIfMissing) {
    const fs::path dir = SharedDataDir();
    if (dir.empty()) return;
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string dbPath = WideToUtf8((dir / L"ImprovementStatistics.db").wstring());
    sqlite3* db = nullptr;
    if (sqlite3_open(dbPath.c_str(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return;
    }
    sqlite3_exec(db, "PRAGMA journal_mode=WAL; PRAGMA busy_timeout=5000;", nullptr, nullptr, nullptr);
    if (sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS Meta (key TEXT PRIMARY KEY, value TEXT);",
                     nullptr, nullptr, nullptr) == SQLITE_OK) {
        const char* sql = onlyIfMissing
            ? "INSERT OR IGNORE INTO Meta(key,value) VALUES('CurrentTelemetryConsent', ?1);"
            : "INSERT INTO Meta(key,value) VALUES('CurrentTelemetryConsent', ?1)"
              " ON CONFLICT(key) DO UPDATE SET value=?1;";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
            const char* val = consent ? "1" : "0";
            sqlite3_bind_text(stmt, 1, val, -1, SQLITE_STATIC);
            sqlite3_step(stmt);
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
}

static std::string LoadResourceBytes(int id) {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!res) return "";
    HGLOBAL h = LoadResource(nullptr, res);
    if (!h) return "";
    DWORD size = SizeofResource(nullptr, res);
    const char* data = (const char*)LockResource(h);
    if (!data || size == 0) return "";
    return std::string(data, size);
}

static std::string StripFrontMatter(const std::string& md) {
    if (md.rfind("---", 0) != 0) return md;
    size_t end = md.find("\n---", 3);
    if (end == std::string::npos) return md;
    size_t newline = md.find('\n', end + 1);
    return newline == std::string::npos ? "" : md.substr(newline + 1);
}

static std::string TrimEdgeNewlines(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == '\r' || s[start] == '\n')) start++;
    size_t end = s.size();
    while (end > start && (s[end - 1] == '\r' || s[end - 1] == '\n')) end--;
    return s.substr(start, end - start);
}

static std::string NormalizeCrlf(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 256);
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r')) out += '\r';
        out += s[i];
    }
    return out;
}

static std::atomic<int> g_licenseDecision = 0; // 0 = undecided, 1 = accept, -1 = reject.
static bool g_telemetryConsentChoice = false;
#define IDC_VW_ACCEPT         301
#define IDC_VW_REJECT         302
#define IDC_VW_TELEMETRY      304
#define WM_VW_LICENSE_SCROLL  (WM_APP + 10)
#define IDT_VW_LICENSE_POLL   10

struct LicenseDialogState {
    HWND hWnd = nullptr;
    HWND edit = nullptr;
    HWND telemetryCheck = nullptr;
    HWND acceptBtn = nullptr;
    HWND rejectBtn = nullptr;
    WNDPROC origEditProc = nullptr;
    HFONT uiFont = nullptr;
    HFONT boldFont = nullptr;
    HFONT titleFont = nullptr;
    HFONT monoFont = nullptr;
    HICON headerIcon = nullptr;
    int dpiScale = 96;

    int headerH = 0;
    int margin = 0;
    int sideW = 0;
    int bodyTop = 0;
    int bodyBottom = 0;
    int footerTop = 0;

    int totalLines = 1;
    int maxTopLine = 0;
    int firstVisLine = 0;
    int sectionLine[3] = { 0, 0, 0 };
    double sectionFrac[3] = { 0.0, 0.1, 0.8 };
    RECT sectionHitRect[3]{};
    double scrollFrac = 0.0;
    int scrollPct = 0;
    int activeSection = 0;
    bool reachedBottom = false;
};

static void UpdateLicenseScrollState(LicenseDialogState* st) {
    if (!st || !st->edit) return;

    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_TRACKPOS;
    const BOOL hasSi = GetScrollInfo(st->edit, SB_VERT, &si);
    const int totalLines = (std::max)(1, (int)SendMessageW(st->edit, EM_GETLINECOUNT, 0, 0));
    const int firstVis = (int)SendMessageW(st->edit, EM_GETFIRSTVISIBLELINE, 0, 0);

    int pageLines = (hasSi && si.nPage > 0) ? (int)si.nPage : 1;
    int maxTop = totalLines - pageLines;
    if (hasSi && si.nPage > 0) {
        int siMaxTop = (si.nMax - si.nMin + 1) - (int)si.nPage;
        if (siMaxTop >= 0) maxTop = siMaxTop;
    }
    if (maxTop < 0) maxTop = 0;

    const int clampedPos = (std::min)((std::max)(firstVis, 0), maxTop);
    double frac = (maxTop > 0) ? ((double)clampedPos / (double)maxTop) : 1.0;
    int pct = (maxTop > 0) ? (int)((clampedPos * 100LL) / maxTop) : 100;
    if (clampedPos >= maxTop) {
        frac = 1.0;
        pct = 100;
    }

    int active = 0;
    const int probeLine = clampedPos + pageLines / 3;
    if (clampedPos >= maxTop || probeLine >= st->sectionLine[2]) active = 2;
    else if (probeLine >= st->sectionLine[1]) active = 1;

    const bool newlyReached = (!st->reachedBottom && clampedPos >= maxTop);
    const bool changed = (firstVis != st->firstVisLine) || (pct != st->scrollPct) ||
                         (active != st->activeSection) || newlyReached ||
                         (totalLines != st->totalLines) || (maxTop != st->maxTopLine);

    st->totalLines = totalLines;
    st->maxTopLine = maxTop;
    st->firstVisLine = firstVis;
    st->scrollFrac = frac;
    st->scrollPct = pct;
    st->activeSection = active;
    if (newlyReached) {
        st->reachedBottom = true;
        if (st->acceptBtn) EnableWindow(st->acceptBtn, TRUE);
    }

    if (changed && st->hWnd) {
        RECT sideRect{ 0, st->headerH, st->margin + st->sideW + 4, st->footerTop };
        InvalidateRect(st->hWnd, &sideRect, FALSE);
        if (newlyReached) {
            RECT client{};
            GetClientRect(st->hWnd, &client);
            RECT footerRect{ 0, st->footerTop, client.right, client.bottom };
            InvalidateRect(st->hWnd, &footerRect, FALSE);
        }
    }
}

static LRESULT CALLBACK LicenseEditSubclassProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<LicenseDialogState*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    LRESULT res = (st && st->origEditProc)
        ? CallWindowProcW(st->origEditProc, hWnd, message, wParam, lParam)
        : DefWindowProcW(hWnd, message, wParam, lParam);
    if (st && st->hWnd) {
        switch (message) {
        case WM_VSCROLL:
        case WM_MOUSEWHEEL:
        case WM_KEYUP:
        case WM_KEYDOWN:
        case WM_LBUTTONUP:
            PostMessageW(st->hWnd, WM_VW_LICENSE_SCROLL, 0, 0);
            break;
        }
    }
    return res;
}

static LRESULT CALLBACK LicenseWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<LicenseDialogState*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    switch (message) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    case WM_CTLCOLORSTATIC:
        if (st && (HWND)lParam == st->edit) {
            HDC editDc = reinterpret_cast<HDC>(wParam);
            SetBkColor(editDc, RGB(255, 255, 255));
            SetTextColor(editDc, RGB(16, 16, 16));
            return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (wParam == IDT_VW_LICENSE_POLL && st) {
            UpdateLicenseScrollState(st);
            return 0;
        }
        break;
    case WM_VW_LICENSE_SCROLL:
        if (st) UpdateLicenseScrollState(st);
        return 0;
    case WM_SETCURSOR:
        if (st && LOWORD(lParam) == HTCLIENT) {
            POINT pt{};
            GetCursorPos(&pt);
            ScreenToClient(hWnd, &pt);
            for (int i = 0; i < 3; ++i) {
                if (PtInRect(&st->sectionHitRect[i], pt)) {
                    SetCursor(LoadCursor(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
        }
        break;
    case WM_LBUTTONDOWN:
        if (st && st->edit) {
            POINT pt{ (short)LOWORD(lParam), (short)HIWORD(lParam) };
            for (int i = 0; i < 3; ++i) {
                if (PtInRect(&st->sectionHitRect[i], pt)) {
                    const int cur = (int)SendMessageW(st->edit, EM_GETFIRSTVISIBLELINE, 0, 0);
                    SendMessageW(st->edit, EM_LINESCROLL, 0, st->sectionLine[i] - cur);
                    UpdateLicenseScrollState(st);
                    SetFocus(st->edit);
                    return 0;
                }
            }
        }
        break;
    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_VW_ACCEPT) {
            if (st && !st->reachedBottom) return 0;
            g_telemetryConsentChoice = (st && st->telemetryCheck &&
                SendMessageW(st->telemetryCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
            g_licenseDecision = 1;
            DestroyWindow(hWnd);
            return 0;
        }
        if (LOWORD(wParam) == IDC_VW_REJECT) {
            g_licenseDecision = -1;
            DestroyWindow(hWnd);
            return 0;
        }
        if (HIWORD(wParam) == EN_VSCROLL && st) {
            UpdateLicenseScrollState(st);
            return 0;
        }
        break;
    case WM_CLOSE:
        g_licenseDecision = -1;
        DestroyWindow(hWnd);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hWnd, &ps);
        if (st) {
            RECT client{};
            GetClientRect(hWnd, &client);
            const int cw = client.right - client.left;
            const int ch = client.bottom - client.top;

            HDC memDC = CreateCompatibleDC(hdc);
            HBITMAP memBmp = CreateCompatibleBitmap(hdc, cw > 0 ? cw : 1, ch > 0 ? ch : 1);
            HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

            auto px = [scale = st->dpiScale](int logical) { return logical * scale / 96; };

            // Main dialog surface
            HBRUSH bodyBrush = CreateSolidBrush(GetSysColor(COLOR_BTNFACE));
            FillRect(memDC, &client, bodyBrush);
            DeleteObject(bodyBrush);

            // Top white header banner (matching standard Windows setup header)
            RECT headerRect{ 0, 0, cw, st->headerH };
            HBRUSH whiteBrush = CreateSolidBrush(RGB(255, 255, 255));
            FillRect(memDC, &headerRect, whiteBrush);
            DeleteObject(whiteBrush);

            HBRUSH sepBrush = CreateSolidBrush(RGB(205, 205, 205));
            RECT headerLine{ 0, st->headerH - 1, cw, st->headerH };
            FillRect(memDC, &headerLine, sepBrush);
            RECT footerLine{ 0, st->footerTop, cw, st->footerTop + 1 };
            FillRect(memDC, &footerLine, sepBrush);

            SetBkMode(memDC, TRANSPARENT);
            const int iconSz = px(42);
            const int textRight = cw - px(24) - iconSz;

            HGDIOBJ oldFont = SelectObject(memDC, st->titleFont);
            SetTextColor(memDC, RGB(16, 16, 16));
            RECT titleRect{ px(20), px(10), textRight, px(30) };
            DrawTextW(memDC, L"Information", -1, &titleRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

            SelectObject(memDC, st->uiFont);
            SetTextColor(memDC, RGB(45, 45, 45));
            RECT subRect{ px(34), px(31), textRight, px(52) };
            DrawTextW(memDC, L"Please read the information below before continuing.", -1, &subRect,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            if (st->headerIcon) {
                DrawIconEx(memDC, cw - px(18) - iconSz, (st->headerH - iconSz) / 2,
                           st->headerIcon, iconSz, iconSz, 0, nullptr, DI_NORMAL);
            }

            // Left scroll-position sidebar
            const int trackX = st->margin + px(2);
            const int trackW = px(9);
            const int trackTop = st->bodyTop + px(2);
            const int trackBottom = st->bodyBottom - px(24);

            RECT trackOuter{ trackX, trackTop, trackX + trackW, trackBottom };
            HBRUSH trackBg = CreateSolidBrush(RGB(224, 224, 224));
            const COLORREF accentColor = st->reachedBottom ? RGB(16, 124, 16) : RGB(0, 103, 192);
            HBRUSH fillBrush = CreateSolidBrush(accentColor);
            FillRect(memDC, &trackOuter, sepBrush);
            RECT trackInner{ trackOuter.left + 1, trackOuter.top + 1, trackOuter.right - 1, trackOuter.bottom - 1 };
            FillRect(memDC, &trackInner, trackBg);

            const int innerH = (std::max)(1, (int)(trackInner.bottom - trackInner.top));
            int fillH = (int)(st->scrollFrac * (double)innerH + 0.5);
            if (fillH < px(4) && st->scrollFrac >= 0.0) fillH = (std::min)(innerH, px(4));
            if (fillH > innerH) fillH = innerH;
            RECT fillRect{ trackInner.left, trackInner.top, trackInner.right, trackInner.top + fillH };
            FillRect(memDC, &fillRect, fillBrush);

            // Section tick markers + clickable section labels aligned along the scroll track
            static const wchar_t* kSectionTitles[3] = {
                L"1. Introduction",
                L"2. AGPLv3+ License",
                L"3. Privacy Notice"
            };
            const int labelX = trackX + trackW + px(9);
            const int labelRight = st->margin + st->sideW - px(2);
            const int labelH = px(20);
            const int minGap = px(24);

            int labelY[3];
            for (int i = 0; i < 3; ++i) {
                int yTick = trackInner.top + (int)(st->sectionFrac[i] * (double)(innerH - 1));
                if (i > 0) {
                    RECT tickR{ trackOuter.left - px(2), yTick, trackOuter.right + px(2), yTick + 1 };
                    FillRect(memDC, &tickR, sepBrush);
                }
                labelY[i] = yTick - labelH / 3;
                if (labelY[i] < trackTop) labelY[i] = trackTop;
                if (labelY[i] > trackBottom - labelH) labelY[i] = trackBottom - labelH;
            }
            for (int i = 1; i < 3; ++i) {
                if (labelY[i] < labelY[i - 1] + minGap) labelY[i] = labelY[i - 1] + minGap;
            }
            for (int i = 2; i >= 0; --i) {
                int maxY = (i == 2) ? (trackBottom - labelH) : (labelY[i + 1] - minGap);
                if (labelY[i] > maxY) labelY[i] = maxY;
            }

            for (int i = 0; i < 3; ++i) {
                RECT lr{ labelX, labelY[i], labelRight, labelY[i] + labelH };
                st->sectionHitRect[i] = lr;
                const bool isActive = (st->activeSection == i);
                SelectObject(memDC, isActive ? st->boldFont : st->uiFont);
                SetTextColor(memDC, isActive ? accentColor : RGB(80, 80, 80));
                DrawTextW(memDC, kSectionTitles[i], -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            }

            // Percentage readout at bottom of sidebar
            SelectObject(memDC, st->reachedBottom ? st->boldFont : st->uiFont);
            SetTextColor(memDC, st->reachedBottom ? RGB(16, 124, 16) : RGB(80, 80, 80));
            std::wstring pctText = st->reachedBottom
                ? L"100% (Read)"
                : (L"Scroll: " + std::to_wstring(st->scrollPct) + L"%");
            RECT pctRect{ trackX, trackBottom + px(5), labelRight, st->bodyBottom };
            DrawTextW(memDC, pctText.c_str(), -1, &pctRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

            // Footer helper text on left of Accept / Reject buttons (below telemetry checkbox row)
            SelectObject(memDC, st->uiFont);
            SetTextColor(memDC, st->reachedBottom ? GetSysColor(COLOR_BTNTEXT) : RGB(95, 95, 95));
            const wchar_t* footerHint = st->reachedBottom
                ? L"Click Accept to proceed with Setup, or Reject to cancel."
                : L"Scroll to the bottom to enable Accept.";
            RECT hintRect{ st->margin, st->footerTop + px(36), cw - st->margin - px(256), ch };
            DrawTextW(memDC, footerHint, -1, &hintRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            DeleteObject(fillBrush);
            DeleteObject(trackBg);
            DeleteObject(sepBrush);

            SelectObject(memDC, oldFont);
            BitBlt(hdc, 0, 0, cw, ch, memDC, 0, 0, SRCCOPY);
            SelectObject(memDC, oldBmp);
            DeleteObject(memBmp);
            DeleteDC(memDC);
        }
        EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hWnd, IDT_VW_LICENSE_POLL);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, message, wParam, lParam);
}

static bool ShowLicenseAgreementDialog(bool& outTelemetryConsent) {
    outTelemetryConsent = false;
    g_telemetryConsentChoice = false;
    const std::wstring sepLine = L"======================================================================\r\n";
    const std::wstring introBody = Utf8ToWide(NormalizeCrlf(TrimEdgeNewlines(StripFrontMatter(LoadResourceBytes(IDR_VW_EULA_MD)))));
    const std::wstring agplBody = Utf8ToWide(NormalizeCrlf(TrimEdgeNewlines(LoadResourceBytes(IDR_VW_AGPL_MD))));
    const std::wstring privacyBody = Utf8ToWide(NormalizeCrlf(TrimEdgeNewlines(StripFrontMatter(LoadResourceBytes(IDR_VW_PRIVACY_MD)))));

    size_t sectionCharPos[3] = { 0, 0, 0 };
    std::wstring wide;
    wide.reserve(introBody.size() + agplBody.size() + privacyBody.size() + 512);

    sectionCharPos[0] = 0;
    wide += sepLine + L"1. INTRODUCTION\r\n" + sepLine + L"\r\n" + introBody + L"\r\n\r\n\r\n";

    sectionCharPos[1] = wide.size();
    wide += sepLine + L"2. AGPLv3+ LICENSE\r\n" + sepLine + L"\r\n" + agplBody + L"\r\n\r\n\r\n";

    sectionCharPos[2] = wide.size();
    wide += sepLine + L"3. PRIVACY NOTICE\r\n" + sepLine + L"\r\n" + privacyBody;

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = LicenseWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"VishwakarmaSetupLicense";
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);

    LicenseDialogState st;
    const int dpi = GetDpiForSystem();
    st.dpiScale = dpi > 0 ? dpi : 96;
    auto px = [scale = st.dpiScale](int logical) { return logical * scale / 96; };

    NONCLIENTMETRICSW ncm{ sizeof(ncm) };
    LOGFONTW baseLf{};
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        baseLf = ncm.lfMessageFont;
    } else {
        GetObjectW(GetStockObject(DEFAULT_GUI_FONT), sizeof(baseLf), &baseLf);
    }
    st.uiFont = CreateFontIndirectW(&baseLf);
    LOGFONTW boldLf = baseLf;
    boldLf.lfWeight = FW_SEMIBOLD;
    st.boldFont = CreateFontIndirectW(&boldLf);
    LOGFONTW titleLf = baseLf;
    titleLf.lfWeight = FW_BOLD;
    titleLf.lfHeight = (LONG)(baseLf.lfHeight * 115 / 100);
    st.titleFont = CreateFontIndirectW(&titleLf);
    st.monoFont = CreateFontW(-MulDiv(9, st.dpiScale, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    st.headerIcon = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                      px(42), px(42), LR_DEFAULTCOLOR);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT winRect{ 0, 0, px(800), px(610) };
    AdjustWindowRectEx(&winRect, style, FALSE, 0);
    const int width = winRect.right - winRect.left;
    const int height = winRect.bottom - winRect.top;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

    st.hWnd = CreateWindowExW(0, wc.lpszClassName, kSetupTitleW, style,
        work.left + ((work.right - work.left) - width) / 2,
        work.top + ((work.bottom - work.top) - height) / 2,
        width, height, nullptr, nullptr, wc.hInstance, &st);
    if (!st.hWnd) {
        for (HFONT f : { st.uiFont, st.boldFont, st.titleFont, st.monoFont }) if (f) DeleteObject(f);
        if (st.headerIcon) DestroyIcon(st.headerIcon);
        return false;
    }

    RECT client{};
    GetClientRect(st.hWnd, &client);
    const int buttonWidth = px(108), buttonHeight = px(30), footerH = px(82);
    st.headerH = px(62);
    st.margin = px(14);
    st.sideW = px(144);
    st.bodyTop = st.headerH + st.margin;
    st.footerTop = client.bottom - footerH;
    st.bodyBottom = st.footerTop - st.margin;

    const int editX = st.margin + st.sideW + px(10);
    const int editW = client.right - editX - st.margin;
    const int editH = st.bodyBottom - st.bodyTop;

    st.edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | ES_MULTILINE | ES_READONLY | ES_NOHIDESEL,
        editX, st.bodyTop, editW, editH,
        st.hWnd, nullptr, wc.hInstance, nullptr);

    const int checkY = st.footerTop + px(9);
    const int checkH = px(22);
    st.telemetryCheck = CreateWindowExW(0, L"BUTTON",
        L"Help improve this software by sending telemetry",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        st.margin, checkY, client.right - 2 * st.margin, checkH,
        st.hWnd, (HMENU)IDC_VW_TELEMETRY, wc.hInstance, nullptr);

    const int btnY = st.footerTop + px(40);
    st.acceptBtn = CreateWindowExW(0, L"BUTTON", L"Accept",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        client.right - st.margin - 2 * buttonWidth - px(8), btnY,
        buttonWidth, buttonHeight, st.hWnd, (HMENU)IDC_VW_ACCEPT, wc.hInstance, nullptr);
    st.rejectBtn = CreateWindowExW(0, L"BUTTON", L"Reject",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        client.right - st.margin - buttonWidth, btnY,
        buttonWidth, buttonHeight, st.hWnd, (HMENU)IDC_VW_REJECT, wc.hInstance, nullptr);

    HFONT fallbackFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HFONT btnFont = st.uiFont ? st.uiFont : fallbackFont;
    if (st.telemetryCheck) {
        SendMessageW(st.telemetryCheck, WM_SETFONT, (WPARAM)btnFont, TRUE);
        SendMessageW(st.telemetryCheck, BM_SETCHECK, BST_UNCHECKED, 0);
    }
    if (st.acceptBtn) {
        SendMessageW(st.acceptBtn, WM_SETFONT, (WPARAM)btnFont, TRUE);
        EnableWindow(st.acceptBtn, FALSE);
    }
    if (st.rejectBtn) SendMessageW(st.rejectBtn, WM_SETFONT, (WPARAM)btnFont, TRUE);

    if (st.edit) {
        SendMessageW(st.edit, WM_SETFONT, (WPARAM)(st.monoFont ? st.monoFont : btnFont), TRUE);
        SendMessageW(st.edit, EM_SETLIMITTEXT, (WPARAM)0x7FFFFFFE, 0);
        SendMessageW(st.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(px(10), px(10)));
        SetWindowTextW(st.edit, wide.c_str());
        SendMessageW(st.edit, EM_SETSEL, 0, 0);

        const int totalLines = (std::max)(1, (int)SendMessageW(st.edit, EM_GETLINECOUNT, 0, 0));
        for (int i = 0; i < 3; ++i) {
            st.sectionLine[i] = (int)SendMessageW(st.edit, EM_LINEFROMCHAR, (WPARAM)sectionCharPos[i], 0);
            st.sectionFrac[i] = (totalLines > 1) ? ((double)st.sectionLine[i] / (double)(totalLines - 1)) : 0.0;
        }

        SetWindowLongPtrW(st.edit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));
        st.origEditProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(st.edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(LicenseEditSubclassProc)));
    }

    UpdateLicenseScrollState(&st);
    SetTimer(st.hWnd, IDT_VW_LICENSE_POLL, 60, nullptr);

    g_licenseDecision = 0;
    ShowWindow(st.hWnd, SW_SHOW);
    UpdateWindow(st.hWnd);
    if (st.edit) SetFocus(st.edit);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(st.hWnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    for (HFONT f : { st.uiFont, st.boldFont, st.titleFont, st.monoFont }) if (f) DeleteObject(f);
    if (st.headerIcon) DestroyIcon(st.headerIcon);
    outTelemetryConsent = g_telemetryConsentChoice;
    return g_licenseDecision == 1;
}

static fs::path PickInstallDir(bool allUsers) {
    if (allUsers) {
        fs::path pf = AllUsersInstallDir();
        std::error_code ec;
        fs::create_directories(pf, ec);
        if (!ec) {
            fs::path probe = pf / L"write_probe.tmp";
            if (WriteFileBytes(probe, "x", 1)) {
                fs::remove(probe, ec);
                return pf;
            }
        }
    }
    return PerUserInstallDir();
}

static bool InstallLauncherExe(const fs::path& dir, const std::string& launcherBytes, std::wstring& error) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::path exe = dir / kAppExeName;
    fs::path exeNew = dir / kAppExeNew;
    fs::path exeOld = dir / kAppExeOld;

    fs::remove(exeOld, ec);
    if (!WriteFileBytes(exeNew, launcherBytes.data(), launcherBytes.size())) {
        error = L"Could not write to installation folder:\n" + dir.wstring();
        return false;
    }
    if (fs::exists(exe)) {
        if (!MoveFileExW(exe.c_str(), exeOld.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            error = std::wstring(L"Could not replace the existing ") + kAppExeName +
                    L". Close the application and retry.";
            fs::remove(exeNew, ec);
            return false;
        }
    }
    if (!MoveFileExW(exeNew.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(exeOld.c_str(), exe.c_str(), 0);
        error = std::wstring(L"Could not activate the new ") + kAppExeName + L".";
        return false;
    }
    return true;
}

static bool InstallEmbeddedPayloadZip(const fs::path& dir, const std::string& zipBytes,
                                      ParsedManifest& outParsed, std::wstring& error) {
    std::error_code ec;
    fs::create_directories(dir, ec);

    wchar_t tempDir[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, tempDir)) { error = L"Could not locate temp folder."; return false; }
    wchar_t tempZip[MAX_PATH]{};
    if (!GetTempFileNameW(tempDir, L"vwz", 0, tempZip)) { error = L"Could not create temp zip file."; return false; }
    fs::path zipPath = tempZip;
    if (!WriteFileBytes(zipPath, zipBytes.data(), zipBytes.size())) {
        fs::remove(zipPath, ec);
        error = L"Could not stage the embedded payload archive.";
        return false;
    }

    fs::path stagingDir = dir / L"_setup_payload.staging";
    fs::remove_all(stagingDir, ec);
    bool extracted = ExtractZipFileToDir(zipPath, stagingDir, error);
    fs::remove(zipPath, ec);
    if (!extracted) {
        fs::remove_all(stagingDir, ec);
        return false;
    }

    std::string manifestBytes, sigBytes;
    if (!ReadFileBytes(stagingDir / kReleaseJsonName, manifestBytes)) {
        fs::remove_all(stagingDir, ec);
        error = std::wstring(L"Embedded payload is missing ") + kReleaseJsonName + L".";
        return false;
    }
    const bool hasSig = ReadFileBytes(stagingDir / kReleaseSigName, sigBytes);
#ifdef _DEBUG
    const bool requireSig = hasSig;
#else
    const bool requireSig = true;
#endif

    if (!ParseSignedManifest(manifestBytes, sigBytes, kChannelStable, false, requireSig, outParsed)) {
        if (!ParseSignedManifest(manifestBytes, sigBytes, kChannelBetaTest, false, requireSig, outParsed)) {
            fs::remove_all(stagingDir, ec);
            error = L"Embedded payload failed manifest or Ed448 signature verification.";
            return false;
        }
    }

    if (Sha256HexOfFile(stagingDir / kCoreDllName) != outParsed.release.coreDllSha256) {
        fs::remove_all(stagingDir, ec);
        error = std::wstring(L"Embedded ") + kCoreDllName + L" failed SHA-256 verification.";
        return false;
    }
    if (kWorkerExeName && Sha256HexOfFile(stagingDir / kWorkerExeName) != outParsed.release.workerExeSha256) {
        fs::remove_all(stagingDir, ec);
        error = std::wstring(L"Embedded ") + kWorkerExeName + L" failed SHA-256 verification.";
        return false;
    }

    fs::path targetDir = dir / Utf8ToWide(outParsed.release.folderTag);
    if (fs::exists(targetDir, ec)) {
        fs::path oldDir = dir / (Utf8ToWide(outParsed.release.folderTag) + L".old");
        fs::remove_all(oldDir, ec);
        if (!MoveFileExW(targetDir.c_str(), oldDir.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            fs::remove_all(stagingDir, ec);
            return true;
        }
        if (!MoveFileExW(stagingDir.c_str(), targetDir.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            MoveFileExW(oldDir.c_str(), targetDir.c_str(), 0);
            fs::remove_all(stagingDir, ec);
            error = L"Could not activate the installed version folder.";
            return false;
        }
        fs::remove_all(oldDir, ec);
    } else {
        if (!MoveFileExW(stagingDir.c_str(), targetDir.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            fs::remove_all(stagingDir, ec);
            error = L"Could not move extracted version folder into place.";
            return false;
        }
    }
    return true;
}

static void CreateDesktopShortcut(const fs::path& targetExe) {
    fs::path desktop = KnownFolder(FOLDERID_Desktop);
    if (desktop.empty()) return;
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, (void**)&link))) return;
    link->SetPath(targetExe.c_str());
    link->SetWorkingDirectory(targetExe.parent_path().c_str());
    link->SetIconLocation(targetExe.c_str(), 0);
    link->SetDescription(kShortcutDesc);
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void**)&file))) {
        file->Save((desktop / kShortcutName).c_str(), TRUE);
        file->Release();
    }
    link->Release();
}

static bool CreateUpgradeScheduledTask(const fs::path& appExe) {
    fs::path schtasks = System32Path(L"schtasks.exe");
    std::wstring cmd = L"\"" + schtasks.wstring() + L"\" /Create /F /TN " + kScheduledTaskName +
        L" /SC DAILY /MO 6 /IT /RL LIMITED /TR \"\\\"" + appExe.wstring() + L"\\\" --background-update\"";
    return RunProcessHidden(schtasks, cmd, 30000) == 0;
}

static void RegisterUninstallEntry(HKEY rootKey, const fs::path& dir, const fs::path& exe, long long version) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(rootKey, kUninstallRegSubKey,
        0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    auto setStr = [&](const wchar_t* name, const std::wstring& val) {
        RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*)val.c_str(),
                       (DWORD)((val.size() + 1) * sizeof(wchar_t)));
    };
    setStr(L"DisplayName", kAppDisplayNameW);
    setStr(L"DisplayIcon", exe.wstring());
    setStr(L"Publisher", L"Ram Shanker");
    setStr(L"InstallLocation", dir.wstring());
    setStr(L"DisplayVersion", std::to_wstring(version));
    setStr(L"UninstallString", L"\"" + exe.wstring() + L"\" --uninstall");
    DWORD one = 1;
    RegSetValueExW(key, L"NoModify", 0, REG_DWORD, (const BYTE*)&one, sizeof(one));
    RegSetValueExW(key, L"NoRepair", 0, REG_DWORD, (const BYTE*)&one, sizeof(one));
    RegCloseKey(key);
}

// ------------------------------------------------------------------ Post-install online update UI
#define IDC_VW_SKIP             303
#define WM_VW_PROGRESS_UPDATE   (WM_APP + 1)
#define WM_VW_PROGRESS_DONE     (WM_APP + 2)
#define IDT_VW_SHOW_DELAY       1
#define IDT_VW_INDET_ANIM       2

static std::wstring FormatDownloadProgressText(uint64_t downloaded, uint64_t total) {
    if (total == 0) return L"";
    const uint64_t clamped = (std::min)(downloaded, total);
    const int pct = (int)((clamped * 100ULL) / total);
    wchar_t buf[128]{};
    if (total >= 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%d%%  (%.1f MB / %.1f MB)", pct,
                   (double)clamped / (1024.0 * 1024.0),
                   (double)total / (1024.0 * 1024.0));
    } else if (total >= 1024ULL) {
        swprintf_s(buf, L"%d%%  (%.0f KB / %.0f KB)", pct,
                   (double)clamped / 1024.0,
                   (double)total / 1024.0);
    } else {
        swprintf_s(buf, L"%d%%  (%llu B / %llu B)", pct,
                   (unsigned long long)clamped,
                   (unsigned long long)total);
    }
    return buf;
}

struct SetupProgressState {
    HWND hWnd = nullptr;
    HWND skipBtn = nullptr;
    HFONT font = nullptr;
    bool ownsFont = false;
    int dpiScale = 96;
    std::atomic<bool> cancel{ false };
    std::mutex mu;
    std::wstring statusText = L"Checking for latest update...";
    std::wstring detailText = L"Connecting to update server...";
    uint64_t downloadedBytes = 0;
    uint64_t totalBytes = 0;
    bool indeterminate = true;
    bool allowCancel = true;
    bool shown = false;
    int animTick = 0;
    ULONGLONG lastPostTick = 0;
};

static LRESULT CALLBACK ProgressWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<SetupProgressState*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    switch (message) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (st) {
            if (wParam == IDT_VW_SHOW_DELAY) {
                KillTimer(hWnd, IDT_VW_SHOW_DELAY);
                if (!st->shown) {
                    st->shown = true;
                    ShowWindow(hWnd, SW_SHOW);
                    UpdateWindow(hWnd);
                }
            } else if (wParam == IDT_VW_INDET_ANIM) {
                bool needRepaint = false;
                {
                    std::lock_guard<std::mutex> lock(st->mu);
                    if (st->indeterminate && st->shown) {
                        st->animTick = (st->animTick + 1) % 60;
                        needRepaint = true;
                    }
                }
                if (needRepaint) InvalidateRect(hWnd, nullptr, FALSE);
            }
        }
        return 0;
    case WM_VW_PROGRESS_UPDATE:
        if (st) {
            bool showNow = (wParam != 0);
            bool allowCancel = true;
            {
                std::lock_guard<std::mutex> lock(st->mu);
                allowCancel = st->allowCancel;
            }
            if (st->skipBtn) EnableWindow(st->skipBtn, allowCancel && !st->cancel.load(std::memory_order_relaxed));
            if (showNow && !st->shown) {
                KillTimer(hWnd, IDT_VW_SHOW_DELAY);
                st->shown = true;
                ShowWindow(hWnd, SW_SHOW);
                UpdateWindow(hWnd);
            }
            if (st->shown) InvalidateRect(hWnd, nullptr, FALSE);
        }
        return 0;
    case WM_VW_PROGRESS_DONE:
        DestroyWindow(hWnd);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_VW_SKIP) {
            SendMessageW(hWnd, WM_CLOSE, 0, 0);
            return 0;
        }
        break;
    case WM_CLOSE:
        if (st) {
            bool canCancel = false;
            {
                std::lock_guard<std::mutex> lock(st->mu);
                canCancel = st->allowCancel;
                if (canCancel) {
                    st->statusText = L"Skipping online update...";
                    st->detailText = L"Launching installed version...";
                    st->indeterminate = true;
                }
            }
            if (canCancel) {
                st->cancel.store(true, std::memory_order_relaxed);
                if (st->skipBtn) EnableWindow(st->skipBtn, FALSE);
                InvalidateRect(hWnd, nullptr, FALSE);
            }
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hWnd, &ps);
        if (st) {
            RECT client{};
            GetClientRect(hWnd, &client);
            const int cw = client.right - client.left;
            const int ch = client.bottom - client.top;

            HDC memDC = CreateCompatibleDC(hdc);
            HBITMAP memBmp = CreateCompatibleBitmap(hdc, cw > 0 ? cw : 1, ch > 0 ? ch : 1);
            HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

            HBRUSH bgBrush = CreateSolidBrush(GetSysColor(COLOR_WINDOW));
            FillRect(memDC, &client, bgBrush);
            DeleteObject(bgBrush);

            auto px = [scale = st->dpiScale](int logical) { return logical * scale / 96; };
            const int margin = px(18);
            const int btnWidth = px(84);

            std::wstring statusCopy, detailCopy;
            uint64_t dlBytes = 0, totBytes = 0;
            bool indet = true;
            int tick = 0;
            {
                std::lock_guard<std::mutex> lock(st->mu);
                statusCopy = st->statusText;
                detailCopy = st->detailText;
                dlBytes = st->downloadedBytes;
                totBytes = st->totalBytes;
                indet = st->indeterminate;
                tick = st->animTick;
            }

            HGDIOBJ oldFont = SelectObject(memDC, st->font);
            SetBkMode(memDC, TRANSPARENT);
            SetTextColor(memDC, GetSysColor(COLOR_WINDOWTEXT));

            RECT statusRect{ margin, margin, cw - margin, margin + px(22) };
            DrawTextW(memDC, statusCopy.c_str(), -1, &statusRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            // Plain horizontal progress bar
            RECT barOuter{ margin, margin + px(28), cw - margin, margin + px(44) };
            HBRUSH borderBrush = CreateSolidBrush(RGB(195, 195, 195));
            HBRUSH trackBrush = CreateSolidBrush(RGB(234, 234, 234));
            HBRUSH fillBrush = CreateSolidBrush(RGB(0, 103, 192));
            FillRect(memDC, &barOuter, borderBrush);
            RECT barInner{ barOuter.left + 1, barOuter.top + 1, barOuter.right - 1, barOuter.bottom - 1 };
            FillRect(memDC, &barInner, trackBrush);

            const int innerW = barInner.right - barInner.left;
            if (innerW > 0) {
                if (!indet && totBytes > 0) {
                    const uint64_t clamped = (std::min)(dlBytes, totBytes);
                    int fillW = (int)((clamped * (uint64_t)innerW) / totBytes);
                    if (fillW > innerW) fillW = innerW;
                    if (fillW > 0) {
                        RECT fillRect{ barInner.left, barInner.top, barInner.left + fillW, barInner.bottom };
                        FillRect(memDC, &fillRect, fillBrush);
                    }
                } else if (indet) {
                    const int segW = (std::max)(px(40), innerW / 4);
                    const int travel = innerW + segW;
                    int x0 = barInner.left + (tick * travel / 60) - segW;
                    int x1 = x0 + segW;
                    if (x0 < barInner.left) x0 = barInner.left;
                    if (x1 > barInner.right) x1 = barInner.right;
                    if (x1 > x0) {
                        RECT fillRect{ x0, barInner.top, x1, barInner.bottom };
                        FillRect(memDC, &fillRect, fillBrush);
                    }
                }
            }
            DeleteObject(fillBrush);
            DeleteObject(trackBrush);
            DeleteObject(borderBrush);

            RECT detailRect{ margin, margin + px(54), cw - margin - btnWidth - px(10), margin + px(82) };
            DrawTextW(memDC, detailCopy.c_str(), -1, &detailRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            SelectObject(memDC, oldFont);
            BitBlt(hdc, 0, 0, cw, ch, memDC, 0, 0, SRCCOPY);
            SelectObject(memDC, oldBmp);
            DeleteObject(memBmp);
            DeleteDC(memDC);
        }
        EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hWnd, IDT_VW_SHOW_DELAY);
        KillTimer(hWnd, IDT_VW_INDET_ANIM);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, message, wParam, lParam);
}

static void RunPostInstallOnlineUpdate(const fs::path& installDir, const ParsedManifest& embeddedParsed,
                                       bool quietMode, long long& outFinalVersion) {
    outFinalVersion = embeddedParsed.release.version;
    const long long embeddedLauncherVer = embeddedParsed.launcher.present
        ? embeddedParsed.launcher.version
        : (long long)VW_LAUNCHER_VERSION;

    if (quietMode) {
        OnlineUpdateResult res;
        CheckAndApplyOnlineUpdate(installDir, embeddedLauncherVer, 0, "", "", nullptr, &res);
        if (res.payloadUpdated && res.installedVersion > outFinalVersion) {
            outFinalVersion = res.installedVersion;
        }
        return;
    }

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = ProgressWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"VishwakarmaSetupProgress";
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);

    SetupProgressState ui;
    const int dpi = GetDpiForSystem();
    ui.dpiScale = dpi > 0 ? dpi : 96;
    auto px = [scale = ui.dpiScale](int logical) { return logical * scale / 96; };

    NONCLIENTMETRICSW ncm{ sizeof(ncm) };
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        ui.font = CreateFontIndirectW(&ncm.lfMessageFont);
        ui.ownsFont = (ui.font != nullptr);
    }
    if (!ui.font) ui.font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT winRect{ 0, 0, px(440), px(116) };
    AdjustWindowRectEx(&winRect, style, FALSE, 0);
    const int width = winRect.right - winRect.left;
    const int height = winRect.bottom - winRect.top;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

    ui.hWnd = CreateWindowExW(0, wc.lpszClassName, kSetupTitleW, style,
        work.left + ((work.right - work.left) - width) / 2,
        work.top + ((work.bottom - work.top) - height) / 2,
        width, height, nullptr, nullptr, wc.hInstance, &ui);
    if (!ui.hWnd) {
        if (ui.ownsFont && ui.font) DeleteObject(ui.font);
        OnlineUpdateResult res;
        CheckAndApplyOnlineUpdate(installDir, embeddedLauncherVer, 0, "", "", nullptr, &res);
        if (res.payloadUpdated && res.installedVersion > outFinalVersion)
            outFinalVersion = res.installedVersion;
        return;
    }

    RECT client{};
    GetClientRect(ui.hWnd, &client);
    const int margin = px(18);
    const int btnW = px(84), btnH = px(28);
    ui.skipBtn = CreateWindowExW(0, L"BUTTON", L"Skip",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        client.right - margin - btnW, margin + px(54), btnW, btnH,
        ui.hWnd, (HMENU)IDC_VW_SKIP, wc.hInstance, nullptr);
    if (ui.skipBtn) SendMessageW(ui.skipBtn, WM_SETFONT, (WPARAM)ui.font, TRUE);

    SetTimer(ui.hWnd, IDT_VW_SHOW_DELAY, 400, nullptr);
    SetTimer(ui.hWnd, IDT_VW_INDET_ANIM, 50, nullptr);

    OnlineUpdateProgress hooks{};
    hooks.cancel = &ui.cancel;
    hooks.ctx = &ui;
    hooks.onPhase = [](const wchar_t* status, const wchar_t* detail, bool indeterminate,
                       bool showImmediately, bool allowCancel, void* rawCtx) {
        auto* s = static_cast<SetupProgressState*>(rawCtx);
        if (s->cancel.load(std::memory_order_relaxed)) return;
        {
            std::lock_guard<std::mutex> lock(s->mu);
            s->statusText = status ? status : L"";
            if (detail && detail[0]) s->detailText = detail;
            s->indeterminate = indeterminate;
            s->allowCancel = allowCancel;
        }
        PostMessageW(s->hWnd, WM_VW_PROGRESS_UPDATE, showImmediately ? 1 : 0, 0);
    };
    hooks.onDownloadProgress = [](uint64_t downloaded, uint64_t total, void* rawCtx) {
        auto* s = static_cast<SetupProgressState*>(rawCtx);
        if (s->cancel.load(std::memory_order_relaxed)) return;
        bool shouldPost = false;
        const ULONGLONG now = GetTickCount64();
        {
            std::lock_guard<std::mutex> lock(s->mu);
            s->downloadedBytes = downloaded;
            s->totalBytes = total;
            s->indeterminate = (total == 0);
            s->detailText = FormatDownloadProgressText(downloaded, total);
            if (downloaded == 0 || downloaded >= total || (now - s->lastPostTick) >= 35) {
                s->lastPostTick = now;
                shouldPost = true;
            }
        }
        if (shouldPost) PostMessageW(s->hWnd, WM_VW_PROGRESS_UPDATE, 1, 0);
    };

    OnlineUpdateResult res;
    std::thread worker([&]() {
        CheckAndApplyOnlineUpdate(installDir, embeddedLauncherVer, 0, "", "", &hooks, &res);
        PostMessageW(ui.hWnd, WM_VW_PROGRESS_DONE, 0, 0);
    });

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(ui.hWnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    worker.join();

    if (ui.ownsFont && ui.font) DeleteObject(ui.font);
    if (res.payloadUpdated && res.installedVersion > outFinalVersion) {
        outFinalVersion = res.installedVersion;
    }
}

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int) {
    bool allUsers = false, quietMode = false, noLaunch = false;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; i++) {
        if (_wcsicmp(argv[i], L"--allUsers") == 0) allUsers = true;
        else if (_wcsicmp(argv[i], L"--quiet") == 0 || _wcsicmp(argv[i], L"--update") == 0) quietMode = true;
        else if (_wcsicmp(argv[i], L"--no-launch") == 0) noLaunch = true;
    }
    if (argv) LocalFree(argv);

    HANDLE mutex = CreateMutexW(nullptr, TRUE, kInstallerLockGlobal);
    if (!mutex) mutex = CreateMutexW(nullptr, TRUE, kInstallerLockLocal);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (!quietMode)
            MessageBoxW(nullptr, (std::wstring(L"Another ") + kSetupTitleW + L" is already running.").c_str(),
                        kSetupTitleW, MB_OK | MB_ICONINFORMATION);
        CloseHandle(mutex);
        return 1;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    std::string launcherBytes = LoadResourceBytes(IDR_VW_LAUNCHER_EXE);
    std::string payloadZipBytes = LoadResourceBytes(IDR_VW_PAYLOAD_ZIP);
    if (launcherBytes.empty() || payloadZipBytes.empty()) {
        if (!quietMode)
            MessageBoxW(nullptr, L"Setup file is corrupted (embedded payload missing). Please download again.",
                        kSetupTitleW, MB_OK | MB_ICONERROR);
        if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
        CoUninitialize();
        return 1;
    }

    bool telemetryConsent = false;
    if (!quietMode && !ShowLicenseAgreementDialog(telemetryConsent)) {
        if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
        CoUninitialize();
        return 1;
    }

    fs::path dir = PickInstallDir(allUsers);
    fs::path exe = dir / kAppExeName;

    std::wstring error;
    ParsedManifest parsed;
    bool installed = InstallLauncherExe(dir, launcherBytes, error) &&
                     InstallEmbeddedPayloadZip(dir, payloadZipBytes, parsed, error);

    if (!installed) {
        if (!quietMode) MessageBoxW(nullptr, error.c_str(), kSetupTitleW, MB_OK | MB_ICONERROR);
    } else {
        if (!quietMode) CreateDesktopShortcut(exe);

        UpdateState st = LoadUpdateState();
        if (!IsValidChannel(st.activeChannel)) st.activeChannel = kChannelStable;
        ChannelState& chState = st.ForChannel(parsed.release.channel);
        if (parsed.release.version >= chState.lastInstalledVersion)
            chState.lastInstalledVersion = parsed.release.version;
        if (parsed.manifestSequence > chState.lastAcceptedManifestSequence)
            chState.lastAcceptedManifestSequence = parsed.manifestSequence;
        if (chState.lastRejectedBadVersion == parsed.release.version)
            chState.lastRejectedBadVersion = 0;
        chState.pendingLaunchVersion = 0;
        chState.pendingLaunchAttempts = 0;
        SaveUpdateState(st);

        // Preserve existing shared local Ed448 installation identity keypair (creates only if missing).
        AccountManager::EnsureInstallationKey();

        // Persist opt-in telemetry preference in ImprovementStatistics.db (Meta table).
        // Interactive Setup writes the user's tickbox choice (0 or 1); silent/update installs
        // preserve any existing preference and default to 0 (OFF) on fresh install.
        SaveTelemetryConsentToDb(telemetryConsent, quietMode /*onlyIfMissing*/);

        PruneChannelFolders(dir, parsed.release.channel, parsed.release.folderTag);

        if (SameDirectory(dir, PerUserInstallDir())) {
            CreateUpgradeScheduledTask(exe);
            RegisterUninstallEntry(HKEY_CURRENT_USER, dir, exe, parsed.release.version);
        } else if (SameDirectory(dir, AllUsersInstallDir())) {
            RegisterUninstallEntry(HKEY_LOCAL_MACHINE, dir, exe, parsed.release.version);
        }

        // Best-effort online update check after offline installation has completed safely.
        long long finalVersion = parsed.release.version;
        RunPostInstallOnlineUpdate(dir, parsed, quietMode, finalVersion);
        if (finalVersion > parsed.release.version) {
            if (SameDirectory(dir, PerUserInstallDir())) {
                RegisterUninstallEntry(HKEY_CURRENT_USER, dir, exe, finalVersion);
            } else if (SameDirectory(dir, AllUsersInstallDir())) {
                RegisterUninstallEntry(HKEY_LOCAL_MACHINE, dir, exe, finalVersion);
            }
        }
    }

    if (installed && !noLaunch && fs::exists(exe)) LaunchProcess(exe, L"");

    CoUninitialize();
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return installed ? 0 : 1;
}

#else
// =================================================================================
// FROZEN LAUNCHER + UPDATER : compiled into Jantar.exe and Mantar.exe
// =================================================================================

static std::atomic<bool> g_updateStagedForRestart{ false };
static std::atomic<bool> g_immediateCheckRequested{ false };
static std::atomic<bool> g_stopUpdaterThread{ false };

static std::wstring g_hostLauncherDir;
static std::wstring g_hostVersionDir;
static std::string  g_hostActiveChannel;
static std::string  g_hostFolderTag;
static std::string  g_hostWorkerSha256;
static int64_t      g_hostInstalledVersion = 0;
static bool         g_hostDevMode = false;

static void __cdecl HostMarkLaunchHealthy() {
    if (g_hostDevMode || g_hostInstalledVersion <= 0) return;
    std::lock_guard<std::mutex> lock(g_stateMutex);
    UpdateState st = LoadUpdateState();
    ChannelState& ch = st.ForChannel(g_hostActiveChannel);
    ch.lastSuccessfulLaunchVersion = g_hostInstalledVersion;
    if (ch.pendingLaunchVersion == g_hostInstalledVersion) {
        ch.pendingLaunchVersion = 0;
        ch.pendingLaunchAttempts = 0;
    }
    SaveUpdateState(st);
}

static bool __cdecl HostIsUpdateStagedForRestart() {
    return g_updateStagedForRestart.load(std::memory_order_relaxed);
}

static void __cdecl HostRequestImmediateUpdateCheck() {
    g_immediateCheckRequested.store(true, std::memory_order_relaxed);
}

static bool __cdecl HostSetActiveChannel(const char* channel) {
    if (!channel || !IsValidChannel(channel)) return false;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        UpdateState st = LoadUpdateState();
        st.activeChannel = channel;
        SaveUpdateState(st);
    }
    g_immediateCheckRequested.store(true, std::memory_order_relaxed);
    return true;
}

static const char* __cdecl HostGetActiveChannel() {
    static std::string s_cached;
    std::lock_guard<std::mutex> lock(g_stateMutex);
    UpdateState st = LoadUpdateState();
    s_cached = IsValidChannel(st.activeChannel) ? st.activeChannel : kChannelStable;
    return s_cached.c_str();
}

// ------------------------------------------------------------------ Update check + payload install
static void RunUpdateCheckOnce(long long runningVersion, const std::string& runningChannel,
                               const std::string& runningFolderTag) {
    OnlineUpdateResult res;
    CheckAndApplyOnlineUpdate(CurrentExeDir(), VW_LAUNCHER_VERSION,
                              runningVersion, runningChannel, runningFolderTag,
                              nullptr, &res);
    if (res.stageReadyForRestart) {
        g_updateStagedForRestart.store(true, std::memory_order_relaxed);
    }
}

// ------------------------------------------------------------------ Background-update / uninstall
static void DeleteUpgradeScheduledTask() {
    fs::path schtasks = System32Path(L"schtasks.exe");
    std::wstring cmd = L"\"" + schtasks.wstring() + L"\" /Delete /F /TN " + kScheduledTaskName;
    RunProcessHidden(schtasks, cmd, 30000);
}

static int RunBackgroundUpdate() {
    UpdateState st = LoadUpdateState();
    const std::string ch = IsValidChannel(st.activeChannel) ? st.activeChannel : kChannelStable;
    auto folders = DiscoverVerifiedFolders(CurrentExeDir(), ch, st.ForChannel(ch).lastRejectedBadVersion);
    if (folders.empty()) {
        const std::string other = (ch == kChannelBetaTest) ? kChannelStable : kChannelBetaTest;
        auto otherFolders = DiscoverVerifiedFolders(CurrentExeDir(), other, st.ForChannel(other).lastRejectedBadVersion);
        if (otherFolders.empty()) return 0; // Developer / unpackaged build.
    }
    RunUpdateCheckOnce(0, "", "");
    return 0;
}

static void RunUninstall() {
    fs::path exeDir = CurrentExeDir();
    const bool isPerUser = SameDirectory(exeDir, PerUserInstallDir());
    const bool isAllUsers = SameDirectory(exeDir, AllUsersInstallDir());
    if (!isPerUser && !isAllUsers) {
        MessageBoxW(nullptr,
                    (std::wstring(L"Uninstall can only be run from an installed copy of ") + kAppDisplayNameW + L".").c_str(),
                    kUninstallTitleW, MB_OK | MB_ICONWARNING);
        return;
    }

    if (isAllUsers) {
        HKEY testKey = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                          0, KEY_WRITE, &testKey) != ERROR_SUCCESS) {
            MessageBoxW(nullptr,
                        L"Administrator privileges are required to uninstall the all-users installation.",
                        kUninstallTitleW, MB_OK | MB_ICONWARNING);
            return;
        }
        RegCloseKey(testKey);
    }

    if (MessageBoxW(nullptr,
                    (std::wstring(L"Remove ") + kAppDisplayNameW + L" from this computer?").c_str(),
                    kUninstallTitleW, MB_YESNO | MB_ICONQUESTION) != IDYES) return;

    std::error_code ec;
    if (isPerUser) DeleteUpgradeScheduledTask();

    fs::path desktop = KnownFolder(FOLDERID_Desktop);
    if (!desktop.empty()) fs::remove(desktop / kShortcutName, ec);

    RegDeleteTreeW(isAllUsers ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, kUninstallRegSubKey);

    // Deletes this app's updater state/staging; when no other Mission Vishwakarma app remains
    // installed on this system, also deletes the shared telemetry database and installation keys.
    fs::remove_all(DataDir(), ec);
    if (!HasOtherInstalledApps(exeDir)) {
        const fs::path shared = SharedDataDir();
        if (!shared.empty()) {
            fs::remove(shared / L"ImprovementStatistics.db", ec);
            fs::remove(shared / L"ImprovementStatistics.db-wal", ec);
            fs::remove(shared / L"ImprovementStatistics.db-shm", ec);
            fs::remove_all(shared / L"Credentials", ec);
            if (fs::exists(shared, ec) && fs::is_empty(shared, ec)) {
                fs::remove(shared, ec);
            }
        }
    }

    MessageBoxW(nullptr,
                (std::wstring(kAppDisplayNameW) + L" has been removed.").c_str(),
                kUninstallTitleW, MB_OK | MB_ICONINFORMATION);

    fs::path cmdExe = System32Path(L"cmd.exe");
    std::wstring line = L"\"" + cmdExe.wstring() +
        L"\" /c ping 127.0.0.1 -n 3 >nul & rmdir /s /q \"" + exeDir.wstring() + L"\"";
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(cmdExe.c_str(), line.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// ------------------------------------------------------------------ TOCTOU-safe DLL loading
static HMODULE VerifyAndLoadCoreDll(const fs::path& dllPath, const std::string& expectedSha256) {
    HANDLE hFile = CreateFileW(dllPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return nullptr;

    std::string actualSha256 = Sha256HexOfHandle(hFile);
    if (actualSha256 != expectedSha256) {
        CloseHandle(hFile);
        return nullptr;
    }

    HMODULE hMod = LoadLibraryExW(dllPath.c_str(), nullptr,
                                  LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    CloseHandle(hFile);
    return hMod;
}

static bool TryLoadChannelCore(const fs::path& installDir, const std::string& channel,
                               HMODULE& outMod, VishwakarmaMainFn& outEntry,
                               VerifiedFolderCandidate& outSelected) {
    UpdateState st = LoadUpdateState();
    ChannelState& chState = st.ForChannel(channel);
    auto candidates = DiscoverVerifiedFolders(installDir, channel, chState.lastRejectedBadVersion);
    if (candidates.empty()) return false;

    for (size_t i = 0; i < candidates.size(); ++i) {
        const auto& cand = candidates[i];
        const long long ver = cand.parsed.release.version;
        const bool hasFallback = (i + 1 < candidates.size());

        if (hasFallback && chState.pendingLaunchVersion == ver &&
            chState.pendingLaunchAttempts >= kMaxConsecutiveFailedLaunches) {
            chState.lastRejectedBadVersion = ver;
            chState.pendingLaunchVersion = 0;
            chState.pendingLaunchAttempts = 0;
            SaveUpdateState(st);
            continue;
        }

        if (ver != chState.lastSuccessfulLaunchVersion) {
            if (chState.pendingLaunchVersion == ver) chState.pendingLaunchAttempts++;
            else {
                chState.pendingLaunchVersion = ver;
                chState.pendingLaunchAttempts = 1;
            }
            SaveUpdateState(st);
        }

        HMODULE hMod = VerifyAndLoadCoreDll(cand.dir / kCoreDllName, cand.parsed.release.coreDllSha256);
        if (!hMod) continue;

        auto entry = reinterpret_cast<VishwakarmaMainFn>(GetProcAddress(hMod, "VishwakarmaMain"));
        if (!entry) {
            FreeLibrary(hMod);
            continue;
        }

        outMod = hMod;
        outEntry = entry;
        outSelected = cand;
        return true;
    }
    return false;
}

// ------------------------------------------------------------------ Launcher Entry Point
int WINAPI wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE, _In_ LPWSTR lpCmdLine, _In_ int nCmdShow) {
    {
        std::error_code ec;
        fs::remove(CurrentExeDir() / kAppExeOld, ec);
    }

    bool backgroundUpdate = false;
    bool uninstall = false;
    std::string requestedChannel;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        if (_wcsicmp(argv[i], L"--background-update") == 0) backgroundUpdate = true;
        else if (_wcsicmp(argv[i], L"--uninstall") == 0) uninstall = true;
        else if (_wcsicmp(argv[i], L"--channel") == 0 && i + 1 < argc) {
            requestedChannel = WideToUtf8(argv[++i]);
        }
    }
    if (argv) LocalFree(argv);

    if (IsValidChannel(requestedChannel)) {
        UpdateState st = LoadUpdateState();
        st.activeChannel = requestedChannel;
        SaveUpdateState(st);
    }

    if (backgroundUpdate) return RunBackgroundUpdate();
    if (uninstall) { RunUninstall(); return 0; }

    fs::path installDir = CurrentExeDir();
    UpdateState st = LoadUpdateState();
    const std::string preferredChannel = IsValidChannel(st.activeChannel) ? st.activeChannel : kChannelStable;
    const std::string fallbackChannel = (preferredChannel == kChannelBetaTest) ? kChannelStable : kChannelBetaTest;

    HMODULE coreMod = nullptr;
    VishwakarmaMainFn coreEntry = nullptr;
    VerifiedFolderCandidate selected;
    std::string loadedChannel;
    bool devMode = false;

    if (TryLoadChannelCore(installDir, preferredChannel, coreMod, coreEntry, selected)) {
        loadedChannel = preferredChannel;
    } else if (TryLoadChannelCore(installDir, fallbackChannel, coreMod, coreEntry, selected)) {
        loadedChannel = fallbackChannel;
    }
#ifdef _DEBUG
    else {
        fs::path devDll = installDir / kCoreDllName;
        if (fs::exists(devDll)) {
            coreMod = LoadLibraryExW(devDll.c_str(), nullptr,
                                     LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (coreMod) {
                coreEntry = reinterpret_cast<VishwakarmaMainFn>(GetProcAddress(coreMod, "VishwakarmaMain"));
                if (!coreEntry) { FreeLibrary(coreMod); coreMod = nullptr; }
                else {
                    devMode = true;
                    loadedChannel = "Debug";
                }
            }
        }
    }
#endif

    if (!coreMod || !coreEntry) {
        MessageBoxW(nullptr,
            (std::wstring(L"Could not verify or load ") + kCoreDllName +
             L".\nPlease re-run " + kSetupTitleW + L" to repair your installation.").c_str(),
            kAppNameW, MB_OK | MB_ICONERROR);
        return 1;
    }

    g_hostLauncherDir = installDir.wstring();
    g_hostVersionDir = devMode ? installDir.wstring() : selected.dir.wstring();
    g_hostActiveChannel = loadedChannel;
    g_hostFolderTag = devMode ? "" : selected.folderTag;
    g_hostWorkerSha256 = devMode ? "" : selected.parsed.release.workerExeSha256;
    g_hostInstalledVersion = devMode ? 0 : selected.parsed.release.version;
    g_hostDevMode = devMode;

    VishwakarmaHostApi hostApi{};
    hostApi.structSize = sizeof(VishwakarmaHostApi);
    hostApi.apiVersion = VISHWAKARMA_HOST_API_VERSION;
    hostApi.launcherVersion = VW_LAUNCHER_VERSION;
    hostApi.flags = devMode ? VW_HOST_FLAG_DEV_MODE : 0u;
    hostApi.launcherDir = g_hostLauncherDir.c_str();
    hostApi.versionDir = g_hostVersionDir.c_str();
    hostApi.activeChannel = g_hostActiveChannel.c_str();
    hostApi.folderTag = g_hostFolderTag.c_str();
    hostApi.installedVersion = g_hostInstalledVersion;
    hostApi.workerExeSha256 = g_hostWorkerSha256.c_str();
    hostApi.MarkLaunchHealthy = &HostMarkLaunchHealthy;
    hostApi.IsUpdateStagedForRestart = &HostIsUpdateStagedForRestart;
    hostApi.RequestImmediateUpdateCheck = &HostRequestImmediateUpdateCheck;
    hostApi.SetActiveChannel = &HostSetActiveChannel;
    hostApi.GetActiveChannel = &HostGetActiveChannel;

    std::thread updaterThread;
    if (!devMode) {
        g_stopUpdaterThread.store(false, std::memory_order_relaxed);
        if (loadedChannel != preferredChannel)
            g_immediateCheckRequested.store(true, std::memory_order_relaxed);

        const long long runVer = g_hostInstalledVersion;
        const std::string runCh = g_hostActiveChannel;
        const std::string runTag = g_hostFolderTag;
        updaterThread = std::thread([runVer, runCh, runTag]() {
            std::mt19937 rng{ std::random_device{}() };
            std::uniform_int_distribution<int> minutes(10, 240);
            while (!g_stopUpdaterThread.load(std::memory_order_relaxed)) {
                long long remainingSeconds = (long long)minutes(rng) * 60;
                while (remainingSeconds > 0 &&
                       !g_stopUpdaterThread.load(std::memory_order_relaxed) &&
                       !g_immediateCheckRequested.load(std::memory_order_relaxed)) {
                    Sleep(1000);
                    remainingSeconds--;
                }
                if (g_stopUpdaterThread.load(std::memory_order_relaxed)) break;
                g_immediateCheckRequested.store(false, std::memory_order_relaxed);
                RunUpdateCheckOnce(runVer, runCh, runTag);
            }
        });
    }

    int exitCode = coreEntry(hInstance, lpCmdLine, nCmdShow, &hostApi);

    if (updaterThread.joinable()) {
        g_stopUpdaterThread.store(true, std::memory_order_relaxed);
        updaterThread.join();
    }
    FreeLibrary(coreMod);

    if (exitCode == VW_EXIT_RESTART_FOR_UPDATE) {
        LaunchProcess(CurrentExePath(), L"");
        return 0;
    }
    return exitCode;
}

#endif // VISHWAKARMA_INSTALLER
