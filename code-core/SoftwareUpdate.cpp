// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// Release / install / launcher / update machinery of Vishwakarma (v2 Chrome-style architecture).
// Design: website/content/software/release.md
//
// This single file is compiled into two lightweight binaries (both link only Win32 + wolfSSL):
// 1. Vishwakarma.exe (VishwakarmaLauncher.vcxproj, default): frozen launcher + updater.
//    Verifies Ed448 manifest + SHA-256 of VishwakarmaCore.dll on every launch, manages
//    Stable / BetaTest channels, 2-failure automatic rollback, 2-folder-per-channel retention,
//    rare launcher self-updates, --background-update, and --uninstall.
// 2. VishwakarmaSetup.exe (VishwakarmaSetup.vcxproj, VISHWAKARMA_INSTALLER defined):
//    quarterly full-fat offline installer embedding Vishwakarma.exe + one signed Stable payload zip.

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

#ifndef VISHWAKARMA_INSTALLER
#include <winhttp.h>
#pragma comment(lib, "Winhttp.lib")
#endif

#pragma comment(lib, "Advapi32.lib")

namespace fs = std::filesystem;

// ------------------------------------------------------------------ Constants
static const wchar_t* kCompanyFolder = L"MissionVishwakarma";
static const wchar_t* kAppExeName = L"Vishwakarma.exe";
static const wchar_t* kCoreDllName = L"VishwakarmaCore.dll";
static const wchar_t* kWorkerExeName = L"VishwakarmaExtension.exe";
static const wchar_t* kReleaseJsonName = L"Vishwakarma_release_details.json";
static const wchar_t* kReleaseSigName = L"Vishwakarma_release_details.json.sig";
static const wchar_t* kScheduledTaskName = L"VishwakarmaUpgrade"; // Every-6-days background updater.

static const char* kChannelStable = "Stable";
static const char* kChannelBetaTest = "BetaTest";
static constexpr size_t kMaxRetainedFoldersPerChannel = 2;
static constexpr int kMaxConsecutiveFailedLaunches = 2;

static const wchar_t* kStableManifestUrl =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/stable/Vishwakarma_release_details.json";
static const wchar_t* kStableManifestSigUrl =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/stable/Vishwakarma_release_details.json.sig";
static const wchar_t* kBetaManifestUrl =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/nightly/Vishwakarma_release_details.json";
static const wchar_t* kBetaManifestSigUrl =
    L"https://github.com/ramshankerji/Vishwakarma/releases/download/nightly/Vishwakarma_release_details.json.sig";

// Ed448 public key matching offline ManifestSigner-02.key (signingKeyId ManifestSigner-02).
static const char* kManifestPublicKeyPem =
    "-----BEGIN PUBLIC KEY-----\n"
    "MEMwBQYDK2VxAzoAmXzXhTor0q722aNXv+eFtiSDhFRzxwFKfVAwsLfulj+hbUUz\n"
    "zjveCEJB9oXRSjxDWmNXDqBeexYA\n"
    "-----END PUBLIC KEY-----\n";

// Resource IDs inside VishwakarmaSetup.exe. Must match VishwakarmaSetup.rc.
#define IDR_VW_LAUNCHER_EXE 201
#define IDR_VW_PAYLOAD_ZIP  202
#define IDR_VW_EULA_MD      203
#define IDR_VW_PRIVACY_MD   204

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

// %LOCALAPPDATA%\MissionVishwakarma : updater state + staging area (not the install folder).
static fs::path DataDir() { return KnownFolder(FOLDERID_LocalAppData) / kCompanyFolder; }
static fs::path StagingDir() { return DataDir() / L"Updates"; }
static fs::path UpdateStatePath() { return DataDir() / L"UpdateState.json"; }
static fs::path PerUserInstallDir() { return KnownFolder(FOLDERID_LocalAppData) / L"Programs" / kCompanyFolder; }
static fs::path AllUsersInstallDir() { return KnownFolder(FOLDERID_ProgramFiles) / kCompanyFolder; }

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
// Depth-aware scanners for machine-generated JSON objects (avoids cross-object key collisions).
static size_t SkipJsonWhitespace(const std::string& s, size_t pos) {
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n'))
        pos++;
    return pos;
}

// Finds the value start offset for a top-level key inside a JSON object string `{ ... }`.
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

// Extracts a `{ ... }` sub-object stored under a top-level key.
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

// Extracts all top-level `{ ... }` elements inside a named `[ ... ]` array.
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

    // Optional launcher block (for rare Vishwakarma.exe self-updates).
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
        if (!IsLowerHex(r.coreDllSha256, 64) || !IsLowerHex(r.workerExeSha256, 64)) continue;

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

// Keeps at most kMaxRetainedFoldersPerChannel (2) folders for `channel`, always preserving
// `keepFolderTag` (e.g. currently running or just-installed folder). Never touches the other channel.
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

#ifdef VISHWAKARMA_INSTALLER
// =================================================================================
// OFFLINE FAT INSTALLER : compiled only into VishwakarmaSetup.exe
// =================================================================================

#include "AccountManager.h"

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

// ------------------------------------------------------------------ License agreement dialog
static std::string StripFrontMatter(const std::string& md) {
    if (md.rfind("---", 0) != 0) return md;
    size_t end = md.find("\n---", 3);
    if (end == std::string::npos) return md;
    size_t newline = md.find('\n', end + 1);
    return newline == std::string::npos ? "" : md.substr(newline + 1);
}

static std::atomic<int> g_licenseDecision = 0; // 0 = undecided, 1 = accept, -1 = reject.
#define IDC_VW_ACCEPT 301
#define IDC_VW_REJECT 302

static LRESULT CALLBACK LicenseWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_VW_ACCEPT) { g_licenseDecision = 1; DestroyWindow(hWnd); return 0; }
        if (LOWORD(wParam) == IDC_VW_REJECT) { g_licenseDecision = -1; DestroyWindow(hWnd); return 0; }
        break;
    case WM_CLOSE:
        g_licenseDecision = -1;
        DestroyWindow(hWnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, message, wParam, lParam);
}

static bool ShowLicenseAgreementDialog() {
    std::string text = "LICENSE & PRIVACY NOTICE\r\n\r\n"
        + StripFrontMatter(LoadResourceBytes(IDR_VW_EULA_MD))
        + "\r\n\r\n========================================\r\n\r\nPRIVACY POLICY\r\n\r\n"
        + StripFrontMatter(LoadResourceBytes(IDR_VW_PRIVACY_MD));
    std::string normalized;
    normalized.reserve(text.size() + 256);
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')) normalized += '\r';
        normalized += text[i];
    }
    std::wstring wide = Utf8ToWide(normalized);

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = LicenseWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"VishwakarmaSetupLicense";
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);

    const int dpi = GetDpiForSystem();
    const int scale = dpi > 0 ? dpi : 96;
    auto px = [scale](int logical) { return logical * scale / 96; };
    const int width = px(720), height = px(640);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    HWND hWnd = CreateWindowExW(0, wc.lpszClassName,
        L"Vishwakarma Setup - License & Privacy Notice",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        (work.right - width) / 2, (work.bottom - height) / 2, width, height,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!hWnd) return false;

    RECT client{};
    GetClientRect(hWnd, &client);
    const int margin = px(12), buttonWidth = px(120), buttonHeight = px(32);
    HWND label = CreateWindowExW(0, L"STATIC",
        L"Please review the License & Privacy Notice below. "
        L"Click Accept to proceed with the installation, or Reject to abort.",
        WS_CHILD | WS_VISIBLE, margin, margin, client.right - 2 * margin, px(34),
        hWnd, nullptr, wc.hInstance, nullptr);
    HWND edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", wide.c_str(),
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY,
        margin, margin + px(38), client.right - 2 * margin,
        client.bottom - 3 * margin - px(38) - buttonHeight,
        hWnd, nullptr, wc.hInstance, nullptr);
    HWND accept = CreateWindowExW(0, L"BUTTON", L"Accept",
        WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
        client.right - margin - 2 * buttonWidth - px(8), client.bottom - margin - buttonHeight,
        buttonWidth, buttonHeight, hWnd, (HMENU)IDC_VW_ACCEPT, wc.hInstance, nullptr);
    HWND reject = CreateWindowExW(0, L"BUTTON", L"Reject",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        client.right - margin - buttonWidth, client.bottom - margin - buttonHeight,
        buttonWidth, buttonHeight, hWnd, (HMENU)IDC_VW_REJECT, wc.hInstance, nullptr);

    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    for (HWND child : { label, edit, accept, reject })
        if (child) SendMessageW(child, WM_SETFONT, (WPARAM)font, TRUE);

    g_licenseDecision = 0;
    ShowWindow(hWnd, SW_SHOW);
    UpdateWindow(hWnd);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hWnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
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

// Replaces Vishwakarma.exe (the frozen launcher) atomically via .new / .old rename swap.
static bool InstallLauncherExe(const fs::path& dir, const std::string& launcherBytes, std::wstring& error) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::path exe = dir / kAppExeName;
    fs::path exeNew = dir / L"Vishwakarma.exe.new";
    fs::path exeOld = dir / L"Vishwakarma.exe.old";

    fs::remove(exeOld, ec);
    if (!WriteFileBytes(exeNew, launcherBytes.data(), launcherBytes.size())) {
        error = L"Could not write to installation folder:\n" + dir.wstring();
        return false;
    }
    if (fs::exists(exe)) {
        if (!MoveFileExW(exe.c_str(), exeOld.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            error = L"Could not replace the existing Vishwakarma.exe. Close the application and retry.";
            fs::remove(exeNew, ec);
            return false;
        }
    }
    if (!MoveFileExW(exeNew.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(exeOld.c_str(), exe.c_str(), 0);
        error = L"Could not activate the new Vishwakarma.exe.";
        return false;
    }
    return true;
}

// Extracts the embedded signed payload zip into <dir>\<folderTag>\ via an atomic staging rename.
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
        error = L"Embedded payload is missing Vishwakarma_release_details.json.";
        return false;
    }
    const bool hasSig = ReadFileBytes(stagingDir / kReleaseSigName, sigBytes);
#ifdef _DEBUG
    const bool requireSig = hasSig; // Allow unsigned Debug dev setup builds when no key is provided.
#else
    const bool requireSig = true;   // Release offline setups ALWAYS verify Ed448 signature.
#endif

    // Try Stable first (expected for offline setup), fall back to BetaTest only if packaged that way.
    std::string channel = kChannelStable;
    if (!ParseSignedManifest(manifestBytes, sigBytes, kChannelStable, false, requireSig, outParsed)) {
        if (!ParseSignedManifest(manifestBytes, sigBytes, kChannelBetaTest, false, requireSig, outParsed)) {
            fs::remove_all(stagingDir, ec);
            error = L"Embedded payload failed manifest or Ed448 signature verification.";
            return false;
        }
        channel = kChannelBetaTest;
    }
    (void)channel;

    // Verify core DLL and extension worker SHA-256 hashes before activating the folder.
    if (Sha256HexOfFile(stagingDir / kCoreDllName) != outParsed.release.coreDllSha256) {
        fs::remove_all(stagingDir, ec);
        error = L"Embedded VishwakarmaCore.dll failed SHA-256 verification.";
        return false;
    }
    if (Sha256HexOfFile(stagingDir / kWorkerExeName) != outParsed.release.workerExeSha256) {
        fs::remove_all(stagingDir, ec);
        error = L"Embedded VishwakarmaExtension.exe failed SHA-256 verification.";
        return false;
    }

    fs::path targetDir = dir / Utf8ToWide(outParsed.release.folderTag);
    if (fs::exists(targetDir, ec)) {
        fs::path oldDir = dir / (Utf8ToWide(outParsed.release.folderTag) + L".old");
        fs::remove_all(oldDir, ec);
        if (!MoveFileExW(targetDir.c_str(), oldDir.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            // Identical version already installed and currently locked by a running instance:
            // treat as already up-to-date rather than failing installation.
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
    link->SetDescription(L"Mission Vishwakarma - CAD / CAM / Engineering");
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void**)&file))) {
        file->Save((desktop / L"Vishwakarma.lnk").c_str(), TRUE);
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
    if (RegCreateKeyExW(rootKey,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MissionVishwakarma",
        0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    auto setStr = [&](const wchar_t* name, const std::wstring& val) {
        RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*)val.c_str(),
                       (DWORD)((val.size() + 1) * sizeof(wchar_t)));
    };
    setStr(L"DisplayName", L"Mission Vishwakarma");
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

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Global\\MissionVishwakarmaInstallerLock");
    if (!mutex) mutex = CreateMutexW(nullptr, TRUE, L"Local\\MissionVishwakarmaInstallerLock");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (!quietMode)
            MessageBoxW(nullptr, L"Another Vishwakarma installer is already running.",
                        L"Vishwakarma Setup", MB_OK | MB_ICONINFORMATION);
        CloseHandle(mutex);
        return 1;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    std::string launcherBytes = LoadResourceBytes(IDR_VW_LAUNCHER_EXE);
    std::string payloadZipBytes = LoadResourceBytes(IDR_VW_PAYLOAD_ZIP);
    if (launcherBytes.empty() || payloadZipBytes.empty()) {
        if (!quietMode)
            MessageBoxW(nullptr, L"Setup file is corrupted (embedded payload missing). Please download again.",
                        L"Vishwakarma Setup", MB_OK | MB_ICONERROR);
        if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
        CoUninitialize();
        return 1;
    }

    if (!quietMode && !ShowLicenseAgreementDialog()) {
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
        if (!quietMode) MessageBoxW(nullptr, error.c_str(), L"Vishwakarma Setup", MB_OK | MB_ICONERROR);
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

        // Preserve existing local Ed448 installation identity keypair (creates only if missing).
        AccountManager::EnsureInstallationKey();

        PruneChannelFolders(dir, parsed.release.channel, parsed.release.folderTag);

        if (SameDirectory(dir, PerUserInstallDir())) {
            CreateUpgradeScheduledTask(exe);
            RegisterUninstallEntry(HKEY_CURRENT_USER, dir, exe, parsed.release.version);
        } else if (SameDirectory(dir, AllUsersInstallDir())) {
            RegisterUninstallEntry(HKEY_LOCAL_MACHINE, dir, exe, parsed.release.version);
        }
    }

    if (installed && !noLaunch && fs::exists(exe)) LaunchProcess(exe, L"");

    CoUninitialize();
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return installed ? 0 : 1;
}

#else
// =================================================================================
// FROZEN LAUNCHER + UPDATER : compiled only into Vishwakarma.exe
// =================================================================================

static std::mutex g_stateMutex;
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

// ------------------------------------------------------------------ HTTPS download (WinHTTP)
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

static bool HttpGet(const std::wstring& url, std::string& out, const fs::path* toFile) {
    out.clear();
    URL_COMPONENTS uc{ sizeof(uc) };
    wchar_t host[256]{}, path[2048]{};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2047;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;

    bool ok = false;
    HINTERNET session = WinHttpOpen(L"VishwakarmaUpdater/2", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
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
    if (request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                      WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
                && WinHttpReceiveResponse(request, nullptr)) {
        DWORD status = 0, statusSize = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            std::ofstream file;
            if (toFile) {
                file.open(*toFile, std::ios::binary | std::ios::trunc);
                if (!file) status = 0;
            }
            std::vector<char> buf(65536);
            DWORD read = 0;
            ok = (status == 200);
            while (ok && WinHttpReadData(request, buf.data(), (DWORD)buf.size(), &read) && read > 0) {
                if (toFile) { file.write(buf.data(), read); ok = file.good(); }
                else out.append(buf.data(), read);
            }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    return ok;
}

// ------------------------------------------------------------------ Launcher self-update (rare)
static bool TrySelfUpdateLauncher(const fs::path& installDir, const ManifestLauncher& ml) {
    if (!ml.present || ml.version <= (long long)VW_LAUNCHER_VERSION) return false;

    std::error_code ec;
    fs::path exe = installDir / kAppExeName;
    fs::path exeNew = installDir / L"Vishwakarma.exe.new";
    fs::path exeOld = installDir / L"Vishwakarma.exe.old";

    // Download directly to same volume so MoveFileExW is atomic; fails cleanly if dir is read-only.
    std::string unused;
    if (!HttpGet(Utf8ToWide(ml.url), unused, &exeNew)) {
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

// ------------------------------------------------------------------ Update check + payload install
// Downloads, verifies, and atomically installs a newer payload zip into <installDir>\<folderTag>\.
static void RunUpdateCheckOnce(long long runningVersion, const std::string& runningChannel,
                               const std::string& runningFolderTag) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\MissionVishwakarmaUpdaterLock");
    if (!mutex) return;
    if (GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(mutex); return; }

    do {
        UpdateState state;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            state = LoadUpdateState();
        }
        const std::string channel = IsValidChannel(state.activeChannel) ? state.activeChannel : kChannelStable;
        const wchar_t* manifestUrl = (channel == kChannelBetaTest) ? kBetaManifestUrl : kStableManifestUrl;
        const wchar_t* sigUrl      = (channel == kChannelBetaTest) ? kBetaManifestSigUrl : kStableManifestSigUrl;

        std::string manifestBytes, sigBytes;
        if (!HttpGet(manifestUrl, manifestBytes, nullptr)) break;
        if (!HttpGet(sigUrl, sigBytes, nullptr)) break;

        ParsedManifest parsed;
        if (!ParseSignedManifest(manifestBytes, sigBytes, channel, true /*requireUnexpired*/,
                                 true /*requireSignature*/, parsed)) break;

        ChannelState& chState = state.ForChannel(channel);
        if (parsed.manifestSequence < chState.lastAcceptedManifestSequence) break; // Rollback guard.

        fs::path installDir = CurrentExeDir();

        // Optional rare launcher self-update (before checking minLauncherVersion).
        long long effectiveLauncherVersion = VW_LAUNCHER_VERSION;
        bool launcherUpdated = false;
        if (parsed.launcher.present && parsed.launcher.version > (long long)VW_LAUNCHER_VERSION) {
            if (TrySelfUpdateLauncher(installDir, parsed.launcher)) {
                effectiveLauncherVersion = parsed.launcher.version;
                launcherUpdated = true;
            }
        }
        if (parsed.release.minLauncherVersion > effectiveLauncherVersion) break;

        const long long newVersion = parsed.release.version;
        if (newVersion == chState.lastRejectedBadVersion) break;
        if (IsVersionBlocked(manifestBytes, newVersion)) break;

        // Determine baseline version already installed for this channel.
        long long highestInstalledForChannel = 0;
        for (const auto& cand : DiscoverVerifiedFolders(installDir, channel, chState.lastRejectedBadVersion)) {
            highestInstalledForChannel = (std::max)(highestInstalledForChannel, cand.parsed.release.version);
        }
        const long long baselineVersion = (runningChannel == channel)
            ? (std::max)(runningVersion, highestInstalledForChannel)
            : highestInstalledForChannel;

        if (runningChannel == channel && runningVersion > 0 && runningVersion < parsed.release.minUpdateFromVersion)
            break;

        const fs::path targetDir = installDir / Utf8ToWide(parsed.release.folderTag);
        if (newVersion <= baselineVersion && fs::exists(targetDir)) {
            if (parsed.manifestSequence > chState.lastAcceptedManifestSequence) {
                std::lock_guard<std::mutex> lock(g_stateMutex);
                UpdateState fresh = LoadUpdateState();
                fresh.ForChannel(channel).lastAcceptedManifestSequence = parsed.manifestSequence;
                SaveUpdateState(fresh);
            }
            if ((runningChannel == channel && highestInstalledForChannel > runningVersion) ||
                (runningChannel != channel && highestInstalledForChannel > 0) || launcherUpdated) {
                g_updateStagedForRestart.store(true, std::memory_order_relaxed);
            }
            break;
        }

        if (parsed.release.url.empty() || parsed.release.fileName.empty() ||
            parsed.release.size <= 0 || !IsLowerHex(parsed.release.sha256, 64)) break;

        std::error_code ec;
        fs::create_directories(StagingDir(), ec);
        fs::path zipPath = StagingDir() / Utf8ToWide(parsed.release.fileName);

        // Reuse already-downloaded intact zip if present.
        bool zipReady = fs::exists(zipPath, ec) &&
                        (long long)fs::file_size(zipPath, ec) == parsed.release.size &&
                        Sha256HexOfFile(zipPath) == parsed.release.sha256;
        if (!zipReady) {
            std::string unused;
            if (!HttpGet(Utf8ToWide(parsed.release.url), unused, &zipPath)) {
                fs::remove(zipPath, ec);
                break;
            }
            if ((long long)fs::file_size(zipPath, ec) != parsed.release.size ||
                Sha256HexOfFile(zipPath) != parsed.release.sha256) {
                fs::remove(zipPath, ec);
                break;
            }
        }

        // Extract into a sibling staging folder on the same volume, verify DLL + worker hashes,
        // write the exact signed manifest + .sig bytes, and atomically rename into place.
        fs::path stagingDir = installDir / (Utf8ToWide(parsed.release.folderTag) + L".staging");
        fs::remove_all(stagingDir, ec);
        std::wstring extractErr;
        if (!ExtractZipFileToDir(zipPath, stagingDir, extractErr)) {
            fs::remove_all(stagingDir, ec);
            break;
        }
        fs::remove(zipPath, ec);

        if (Sha256HexOfFile(stagingDir / kCoreDllName) != parsed.release.coreDllSha256 ||
            Sha256HexOfFile(stagingDir / kWorkerExeName) != parsed.release.workerExeSha256) {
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

        if (runningVersion > 0 || runningChannel != channel) {
            g_updateStagedForRestart.store(true, std::memory_order_relaxed);
        }
    } while (false);

    ReleaseMutex(mutex);
    CloseHandle(mutex);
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
        // Also check the other channel so unpackaged dev builds don't poll GitHub unnecessarily.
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
                    L"Uninstall can only be run from an installed copy of Mission Vishwakarma.",
                    L"Vishwakarma Uninstall", MB_OK | MB_ICONWARNING);
        return;
    }

    if (isAllUsers) {
        HKEY testKey = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                          0, KEY_WRITE, &testKey) != ERROR_SUCCESS) {
            MessageBoxW(nullptr,
                        L"Administrator privileges are required to uninstall the all-users installation.",
                        L"Vishwakarma Uninstall", MB_OK | MB_ICONWARNING);
            return;
        }
        RegCloseKey(testKey);
    }

    if (MessageBoxW(nullptr, L"Remove Mission Vishwakarma from this computer?",
                    L"Vishwakarma Uninstall", MB_YESNO | MB_ICONQUESTION) != IDYES) return;

    std::error_code ec;
    if (isPerUser) DeleteUpgradeScheduledTask();

    fs::path desktop = KnownFolder(FOLDERID_Desktop);
    if (!desktop.empty()) fs::remove(desktop / L"Vishwakarma.lnk", ec);

    RegDeleteTreeW(isAllUsers ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\MissionVishwakarma");

    fs::remove_all(DataDir(), ec);

    MessageBoxW(nullptr, L"Mission Vishwakarma has been removed.",
                L"Vishwakarma Uninstall", MB_OK | MB_ICONINFORMATION);

    fs::path cmdExe = System32Path(L"cmd.exe");
    std::wstring line = L"\"" + cmdExe.wstring() +
        L"\" /c ping 127.0.0.1 -n 3 >nul & rmdir /s /q \"" + exeDir.wstring() + L"\"";
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(cmdExe.c_str(), line.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// ------------------------------------------------------------------ TOCTOU-safe DLL loading
static HMODULE VerifyAndLoadCoreDll(const fs::path& dllPath, const std::string& expectedSha256) {
    // Open denying write and delete sharing so the DLL cannot be swapped between SHA-256 and load.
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

// Selects, rollback-guards, verifies, and loads the best verified VishwakarmaCore.dll for `channel`.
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

        // 2-failure automatic crash rollback: if this version already failed to reach
        // MarkLaunchHealthy() twice in a row AND another verified fallback folder exists,
        // reject it and roll back to the next-highest verified folder.
        if (hasFallback && chState.pendingLaunchVersion == ver &&
            chState.pendingLaunchAttempts >= kMaxConsecutiveFailedLaunches) {
            chState.lastRejectedBadVersion = ver;
            chState.pendingLaunchVersion = 0;
            chState.pendingLaunchAttempts = 0;
            SaveUpdateState(st);
            continue;
        }

        // Persist the attempt BEFORE loading the DLL so a crash inside DllMain or D3D12 init counts.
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
    // Best-effort cleanup of a parked launcher binary from a prior self-update.
    {
        std::error_code ec;
        fs::remove(CurrentExeDir() / L"Vishwakarma.exe.old", ec);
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
        // E.g. user just switched to BetaTest before the first BetaTest folder finished downloading.
        loadedChannel = fallbackChannel;
    }
#ifdef _DEBUG
    else {
        // Developer local build mode (Debug ONLY — never compiled into Release binaries):
        // load sibling VishwakarmaCore.dll directly without a signed manifest.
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
            L"Could not verify or load VishwakarmaCore.dll.\n"
            L"Please re-run Vishwakarma Setup to repair your installation.",
            L"Vishwakarma", MB_OK | MB_ICONERROR);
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

    // Start the background updater thread for installed builds (inactive in Debug dev mode).
    std::thread updaterThread;
    if (!devMode) {
        g_stopUpdaterThread.store(false, std::memory_order_relaxed);
        // If the user switched channels while no folder existed for the new channel, fetch immediately.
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
