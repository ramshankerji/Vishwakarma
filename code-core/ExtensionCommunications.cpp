// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host-side extension IPC command handler. See ExtensionCommunications.h and
// website/content/software/extensions.md for the full design. Every message
// arriving from a worker is treated as hostile input and validated before it
// touches the model.

#include "preCompiledHeadersWindows.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "विश्वकर्मा.h"
#include "ExtensionBinaryIPC.h"
#include "ExtensionCommunications.h"
#include "ExtensionIPC.pb.h"
#include "RenderPage2D.h" // Cad2DIsActivePage2D: DXF imports need an open Page2D.
#include "SoftwareUpdate.h"

#include <wolfssl/options.h>
#include <wolfssl/wolfcrypt/wc_port.h>
#include <wolfssl/wolfcrypt/sha256.h>

#include <windows.h>
#include <commdlg.h>

namespace ExtensionCommunications {

namespace {

// Validation limits: a worker violating any of these is terminated.
constexpr uint64_t  kMaxStdFileBytes   = 512ull * 1024 * 1024;          // Legacy single-message limit (STD).
constexpr uint64_t  kMaxDxfFileBytes   = 4ull * 1024 * 1024 * 1024;     // Chunked streaming limit (DXF).
constexpr size_t    kStreamChunkBytes  = 4u * 1024 * 1024;              // 4 MiB host->worker stream chunk.
constexpr uint32_t  kMaxMessageBytes   = 64u * 1024 * 1024;             // Per worker->host message.
constexpr size_t    kMaxImportedNodes  = 2'000'000;
constexpr size_t    kMaxImportedMembers= 4'000'000;
constexpr size_t    kMaxProfileDesignationBytes = 64; // Longest catalog designation is ~20 bytes.
constexpr size_t    kMaxImported2DLines    = 10'000'000;
constexpr size_t    kMaxImported2DTexts    = 2'000'000;
constexpr size_t    kMaxImported2DPolygons = 2'000'000;
constexpr size_t    kMaxImported2DPolylines = 2'000'000;
constexpr size_t    kMaxImported2DCircles  = 2'000'000;
constexpr size_t    kMaxImported2DArcs     = 2'000'000;
constexpr size_t    kMaxImported2DEllipses = 500'000;
constexpr size_t    kMaxImported2DPoints   = 1'000'000;
constexpr size_t    kMaxImported2DLeaders  = 500'000;
constexpr size_t    kMaxImported2DDimensions = 500'000;
constexpr size_t    kMaxImported2DHatches  = 500'000;
constexpr size_t    kMaxImported2DHatchLoops = 10'000;
constexpr size_t    kMaxImported2DNurbs    = 500'000;
constexpr size_t    kMaxImported2DNurbsControlPoints = 100'000;
constexpr size_t    kMaxImported2DLayers   = 16'384;
constexpr size_t    kMaxImported2DPolylinePoints = 200'000;
constexpr size_t    kMaxImported2DTextBytes = 4096;            // Per text element.
constexpr uint32_t  kMaxPolygonSegments = 512;
constexpr size_t    kMaxImported2DAssetDefinitions = 32'768;
constexpr size_t    kMaxImported2DAssetInserts     = 2'000'000;
constexpr size_t    kMaxImported2DAssetMasters     = 1'000'000; // Master elements per definition (covers jumbo XREF blocks).
constexpr ULONGLONG kImportTimeoutMs   = 180'000;              // Base wall-clock timeout.
constexpr ULONGLONG kMaxImportTimeoutMs = 1'800'000;           // 30-min cap for multi-hundred-MB files.

HWND FirstWindowHandleForDialogs() {
    uint16_t* windowList = publishedWindowIndexes.load(std::memory_order_acquire);
    uint16_t windowCount = publishedWindowCount.load(std::memory_order_acquire);
    return windowCount > 0 ? allWindows[windowList[0]].hWnd : nullptr;
}

std::wstring ShowOpenFileDialog(const wchar_t* filter, const wchar_t* defaultExtension) {
    wchar_t fileName[MAX_PATH] = {};

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = FirstWindowHandleForDialogs();
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = fileName;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = defaultExtension;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetOpenFileNameW(&ofn)) return {};
    return fileName;
}

std::wstring ShowOpenStdDialog() {
    return ShowOpenFileDialog(L"STAAD input files (*.std)\0*.std\0All files (*.*)\0*.*\0", L"std");
}

std::wstring ShowOpenDxfDialog() {
    return ShowOpenFileDialog(L"AutoCAD DXF files (*.dxf)\0*.dxf\0All files (*.*)\0*.*\0", L"dxf");
}

std::string Utf8FromWide(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), (int)wide.size(), nullptr, 0, nullptr, nullptr);
    std::string utf8(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), (int)wide.size(), utf8.data(), size, nullptr, nullptr);
    return utf8;
}

std::wstring ExecutableDirectory() {
    return CoreVersionDir();
}

// Computes lowercase SHA-256 of an already-opened handle (rewinding it first).
std::string Sha256HexOfHandle(HANDLE fileHandle) {
    static bool s_wcInited = (wolfCrypt_Init() == 0);
    if (!s_wcInited || fileHandle == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(fileHandle, zero, nullptr, FILE_BEGIN)) return {};
    wc_Sha256 sha{};
    if (wc_InitSha256(&sha) != 0) return {};
    bool ok = true;
    byte buf[65536];
    DWORD read = 0;
    while (ReadFile(fileHandle, buf, sizeof(buf), &read, nullptr) && read > 0) {
        if (wc_Sha256Update(&sha, buf, static_cast<word32>(read)) != 0) {
            ok = false;
            break;
        }
    }
    byte digest[WC_SHA256_DIGEST_SIZE]{};
    std::string result;
    if (ok && wc_Sha256Final(&sha, digest) == 0) {
        char hex[2 * WC_SHA256_DIGEST_SIZE + 1];
        for (size_t i = 0; i < WC_SHA256_DIGEST_SIZE; ++i)
            snprintf(hex + 2 * i, 3, "%02x", digest[i]);
        result.assign(hex, 2 * WC_SHA256_DIGEST_SIZE);
    }
    wc_Sha256Free(&sha);
    return result;
}

#ifdef _DEBUG
std::wstring StdImportTempPath(const wchar_t* leaf) {
    wchar_t tempDir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tempDir);
    return std::wstring(tempDir) + leaf;
}
#endif

// Per-importer constants: which bundled extension to launch and where its
// diagnostics land. Every importer worker speaks the same wire protocol.
struct ImporterProfile {
    const wchar_t* extensionSubdir;  // Folder under "<exe dir>\extensions"
    const wchar_t* stderrLogLeaf;
    const wchar_t* resultMarkerLeaf;
    const char*    logTag;           // Console prefix.
};

constexpr ImporterProfile kStdImporter{
    L"Interoperability-STD",
    L"vishwakarma_std_import_stderr.log",
    L"vishwakarma_std_import_result.log",
    "[std-importer]" };

constexpr ImporterProfile kDxfImporter{
    L"Interoperability-DXF",
    L"vishwakarma_dxf_import_stderr.log",
    L"vishwakarma_dxf_import_result.log",
    "[dxf-importer]" };

// Writes a one-line outcome marker in Debug builds so an import can be verified
// independently of the app's console (which is redirected to its own window via
// AllocConsole). Disabled in Release to avoid fixed-name %TEMP% files and leaking
// full user file paths.
void WriteImportResultMarker(const ImporterProfile& profile, const std::string& line) {
#ifdef _DEBUG
    std::ofstream marker(std::filesystem::path(StdImportTempPath(profile.resultMarkerLeaf)),
        std::ios::binary | std::ios::trunc);
    if (marker) marker << line << "\n";
#else
    (void)profile;
    (void)line;
#endif
}

std::string TailOfStderrLog(const ImporterProfile& profile) {
#ifdef _DEBUG
    std::ifstream log(std::filesystem::path(StdImportTempPath(profile.stderrLogLeaf)), std::ios::binary);
    if (!log) return {};
    log.seekg(0, std::ios::end);
    const std::streamoff size = log.tellg();
    const std::streamoff tail = (std::min<std::streamoff>)(size, 2000);
    log.seekg(size - tail);
    std::string text(static_cast<size_t>(tail), '\0');
    log.read(text.data(), tail);
    return text;
#else
    (void)profile;
    return {};
#endif
}

struct WorkerProcess {
    PROCESS_INFORMATION process{};
    HANDLE stdinWrite = nullptr;  // Host writes the request here.
    HANDLE stdoutRead = nullptr;  // Host reads worker messages here.

    ~WorkerProcess() {
        if (stdinWrite) CloseHandle(stdinWrite);
        if (stdoutRead) CloseHandle(stdoutRead);
        if (process.hProcess) {
            // If the worker is still running at teardown, something went wrong: kill it.
            if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT) {
                TerminateProcess(process.hProcess, 1);
            }
            CloseHandle(process.hProcess);
        }
        if (process.hThread) CloseHandle(process.hThread);
    }
};

bool SpawnImportWorker(WorkerProcess& worker, const ImporterProfile& profile, std::string& error) {
    const std::wstring extensionDir = ExecutableDirectory() + L"\\extensions\\" + profile.extensionSubdir;
    if (!std::filesystem::exists(std::filesystem::path(extensionDir) / L"main.py")) {
        error = "Extension not found: " + Utf8FromWide(extensionDir) +
                "\\main.py (was the post-build extension deploy step run?)";
        return false;
    }
    const std::wstring workerExe = ExecutableDirectory() + L"\\JantarExtension.exe";
    if (!std::filesystem::exists(std::filesystem::path(workerExe))) {
        error = "Extension worker not found: " + Utf8FromWide(workerExe) +
                " (build JantarExtension.vcxproj / re-run the installer)";
        return false;
    }

    // In installed (non-dev) builds, verify JantarExtension.exe SHA-256 against the
    // Ed448-signed manifest's workerExeSha256 while holding a FILE_SHARE_READ handle across
    // CreateProcessW so the binary cannot be swapped between check and launch (TOCTOU).
    HANDLE workerLockHandle = INVALID_HANDLE_VALUE;
    if (!CoreIsDevMode()) {
        const std::string expectedHash = CoreWorkerExeSha256();
        if (expectedHash.size() != 64) {
            error = "Extension worker hash missing from verified release manifest.";
            return false;
        }
        workerLockHandle = CreateFileW(workerExe.c_str(), GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (workerLockHandle == INVALID_HANDLE_VALUE) {
            error = "Could not open JantarExtension.exe for integrity verification.";
            return false;
        }
        const std::string actualHash = Sha256HexOfHandle(workerLockHandle);
        if (actualHash != expectedHash) {
            CloseHandle(workerLockHandle);
            error = "JantarExtension.exe failed SHA-256 integrity verification.";
            return false;
        }
    }

    SECURITY_ATTRIBUTES inheritable{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };

    HANDLE stdinRead = nullptr, stdinWrite = nullptr;
    HANDLE stdoutRead = nullptr, stdoutWrite = nullptr;
    if (!CreatePipe(&stdinRead, &stdinWrite, &inheritable, 16 * 1024 * 1024) ||
        !CreatePipe(&stdoutRead, &stdoutWrite, &inheritable, 16 * 1024 * 1024)) {
        error = "CreatePipe failed";
        if (stdinRead) CloseHandle(stdinRead);
        if (stdinWrite) CloseHandle(stdinWrite);
        if (workerLockHandle != INVALID_HANDLE_VALUE) CloseHandle(workerLockHandle);
        return false;
    }
    // Only the child-side ends may be inherited by the worker.
    SetHandleInformation(stdinWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0);

#ifdef _DEBUG
    // Worker stderr goes to a log file in Debug builds so parse tracebacks are diagnosable.
    HANDLE stderrLog = CreateFileW(StdImportTempPath(profile.stderrLogLeaf).c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        &inheritable, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
    // In Release builds, sink worker stderr to NUL rather than writing fixed-name %TEMP% logs.
    HANDLE stderrLog = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &inheritable, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
#endif

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = stdinRead;
    startup.hStdOutput = stdoutWrite;
    startup.hStdError = (stderrLog != INVALID_HANDLE_VALUE) ? stderrLog : GetStdHandle(STD_ERROR_HANDLE);

    // Self-contained frozen-CPython worker shipped next to Jantar.exe: no Python
    // installation, no pip packages, no DLLs. Unbuffered pipes and the curated frozen
    // stdlib are built in. Still no AppContainer - that is the next hardening step.
    std::wstring commandLine = L"\"" + workerExe + L"\" main.py";
    const BOOL created = CreateProcessW(workerExe.c_str(), commandLine.data(), nullptr, nullptr,
        TRUE /*inherit handles*/, CREATE_NO_WINDOW, nullptr, extensionDir.c_str(),
        &startup, &worker.process);

    if (workerLockHandle != INVALID_HANDLE_VALUE) CloseHandle(workerLockHandle);

    // Child-side handles are duplicated into the worker; release the host copies.
    CloseHandle(stdinRead);
    CloseHandle(stdoutWrite);
    if (stderrLog != INVALID_HANDLE_VALUE) CloseHandle(stderrLog);

    if (!created) {
        error = "Failed to launch JantarExtension.exe. Win32 error " +
                std::to_string(GetLastError());
        CloseHandle(stdinWrite);
        CloseHandle(stdoutRead);
        return false;
    }

    worker.stdinWrite = stdinWrite;
    worker.stdoutRead = stdoutRead;
    return true;
}

bool WriteAll(HANDLE pipe, const void* data, size_t size, std::string& error) {
    const uint8_t* cursor = static_cast<const uint8_t*>(data);
    size_t remaining = size;
    while (remaining > 0) {
        DWORD written = 0;
        const DWORD chunk = (DWORD)(std::min<size_t>)(remaining, 4 * 1024 * 1024);
        if (!WriteFile(pipe, cursor, chunk, &written, nullptr) || written == 0) {
            error = "Worker closed the pipe while receiving the file (see stderr log)";
            return false;
        }
        cursor += written;
        remaining -= written;
    }
    return true;
}

// Reads exactly `size` bytes, polling so the wall-clock deadline and worker
// liveness are enforced (anonymous pipes have no native read timeout).
bool ReadExact(const WorkerProcess& worker, uint8_t* buffer, uint32_t size,
    ULONGLONG deadlineTick, std::string& error) {
    uint32_t received = 0;
    while (received < size) {
        DWORD available = 0;
        if (!PeekNamedPipe(worker.stdoutRead, nullptr, 0, nullptr, &available, nullptr)) {
            error = "Worker pipe closed unexpectedly";
            return false;
        }
        if (available == 0) {
            if (GetTickCount64() > deadlineTick) {
                error = "Import timed out";
                return false;
            }
            if (WaitForSingleObject(worker.process.hProcess, 0) != WAIT_TIMEOUT) {
                // Process exited; drain whatever is left before giving up.
                if (!PeekNamedPipe(worker.stdoutRead, nullptr, 0, nullptr, &available, nullptr) || available == 0) {
                    error = "Worker exited before completing the import (see stderr log)";
                    return false;
                }
            } else {
                Sleep(1);
                continue;
            }
        }
        DWORD toRead = (std::min<DWORD>)(available, size - received);
        DWORD readBytes = 0;
        if (!ReadFile(worker.stdoutRead, buffer + received, toRead, &readBytes, nullptr) || readBytes == 0) {
            error = "ReadFile on worker pipe failed";
            return false;
        }
        received += readBytes;
    }
    return true;
}

bool SendImportRequest(const WorkerProcess& worker, const std::wstring& stdFilePath, std::string& error) {
    std::ifstream file(std::filesystem::path(stdFilePath), std::ios::binary | std::ios::ate);
    if (!file) {
        error = "Could not open file: " + Utf8FromWide(stdFilePath);
        return false;
    }
    const std::streamoff fileSize = file.tellg();
    if (fileSize < 0 || (uint64_t)fileSize > kMaxStdFileBytes) {
        error = "File exceeds the " + std::to_string(kMaxStdFileBytes >> 20) + " MiB import limit";
        return false;
    }
    std::string fileBytes(static_cast<size_t>(fileSize), '\0');
    file.seekg(0);
    file.read(fileBytes.data(), fileSize);

    vishwakarma::extension::v1::HostToWorker request;
    auto* import = request.mutable_import_file_request();
    import->set_file_name(Utf8FromWide(std::filesystem::path(stdFilePath).filename().wstring()));
    import->set_file_bytes(std::move(fileBytes));

    std::string payload;
    if (!request.SerializeToString(&payload)) {
        error = "Failed to serialize the import request";
        return false;
    }
    const uint32_t length = static_cast<uint32_t>(payload.size());
    uint8_t prefix[4] = {
        static_cast<uint8_t>(length),
        static_cast<uint8_t>(length >> 8),
        static_cast<uint8_t>(length >> 16),
        static_cast<uint8_t>(length >> 24)
    };
    return WriteAll(worker.stdinWrite, prefix, sizeof(prefix), error) &&
           WriteAll(worker.stdinWrite, payload.data(), payload.size(), error);
}

bool AppendValidatedBatch(const vishwakarma::extension::v1::CreateGeometryBatch& batch,
    ImportedStructuralModel& model, std::unordered_set<uint32_t>& seenNodeIds, std::string& error) {
    if (model.nodes.size() + batch.nodes_size() > kMaxImportedNodes) {
        error = "Worker exceeded the node cap";
        return false;
    }
    if (model.members.size() + batch.members_size() > kMaxImportedMembers) {
        error = "Worker exceeded the member cap";
        return false;
    }
    for (const auto& node : batch.nodes()) {
        if (node.node_id() == 0 ||
            !std::isfinite(node.x()) || !std::isfinite(node.y()) || !std::isfinite(node.z())) {
            error = "Worker sent an invalid node (zero id or non-finite coordinate)";
            return false;
        }
        if (!seenNodeIds.insert(node.node_id()).second) continue; // Ignore duplicate ids.
        model.nodes.push_back({ node.node_id(), (float)node.x(), (float)node.y(), (float)node.z() });
    }
    for (const auto& member : batch.members()) {
        if (member.member_id() == 0 || member.start_node_id() == 0 || member.end_node_id() == 0) {
            error = "Worker sent an invalid member (zero id)";
            return false;
        }
        // Overlong designations are certainly garbage: treat as unmapped rather than fail the import.
        std::string designation = member.profile_designation();
        if (designation.size() > kMaxProfileDesignationBytes) designation.clear();
        // Bad parameters degrade to 0 (= catalog default dimensions), never fail the import.
        auto safeParameter = [](double value) { return std::isfinite(value) && value > 0.0 ? value : 0.0; };
        model.members.push_back({ member.member_id(), member.start_node_id(), member.end_node_id(),
            std::move(designation),
            safeParameter(member.user_parameter1()), safeParameter(member.user_parameter2()) });
    }
    return true;
}

// ---------- High-performance Binary POD decoder for 2D importers ----------

ImportedPage2DStyle UnpackBinaryStyle(const ExtensionBinaryIPC::WireStyle& src) {
    ImportedPage2DStyle out{};
    if ((src.flags & ExtensionBinaryIPC::kStyleFlagHasStyle) == 0u) return out;
    out.hasStyle = true;
    out.hasColor = (src.flags & ExtensionBinaryIPC::kStyleFlagHasColor) != 0u;
    out.colorABGR = out.hasColor ? (src.colorABGR | 0xFF000000u) : 0xFF000000u;
    out.layerKey = src.layerKey;
    out.propertyMode = src.flags & 0x1FFu;
    const uint32_t lt = (src.flags >> 9) & 0x7u;
    out.lineType = static_cast<uint8_t>(lt <= 6u ? lt : 0u);
    const uint32_t tm = (src.flags >> 12) & 0x3u;
    out.printThicknessMode = static_cast<uint8_t>(tm <= 2u ? tm : 1u);
    out.printThickness = (std::isfinite(src.printThickness) && src.printThickness > 0.0f &&
                          src.printThickness <= 1000.0f) ? src.printThickness : 1.0f;
    return out;
}

template <typename T>
bool ReadPodFromBuffer(const uint8_t* data, size_t size, size_t& offset, T& out) {
    if (offset + sizeof(T) > size) return false;
    std::memcpy(&out, data + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

template <typename Vec>
void ReserveGeometrically(Vec& vec, size_t add) {
    const size_t needed = vec.size() + add;
    if (vec.capacity() < needed) {
        vec.reserve((std::max)(needed, vec.capacity() * 2));
    }
}

template <typename TargetContainer>
bool DecodeBinaryGeometryFrame(ExtensionBinaryIPC::MsgType type, uint32_t count,
    const uint8_t* data, size_t size, bool isAssetMaster, TargetContainer& dst, std::string& error) {
    using namespace ExtensionBinaryIPC;

    const auto checkCap = [&](size_t current, size_t add, size_t cap, const char* what) -> bool {
        if (current + add > cap) {
            error = std::string("Worker exceeded the 2D ") + what + " cap";
            return false;
        }
        return true;
    };

    switch (type) {
    case MsgType::Lines: {
        if (static_cast<size_t>(count) * sizeof(WireLine) != size) {
            error = "Malformed binary 2D lines frame";
            return false;
        }
        if (!isAssetMaster && !checkCap(dst.lines.size(), count, kMaxImported2DLines, "line")) return false;
        ReserveGeometrically(dst.lines, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WireLine w{};
            std::memcpy(&w, data + off, sizeof(w));
            off += sizeof(w);
            if (!std::isfinite(w.x1) || !std::isfinite(w.y1) ||
                !std::isfinite(w.x2) || !std::isfinite(w.y2)) {
                error = "Worker sent a 2D line with non-finite coordinates";
                return false;
            }
            dst.lines.push_back({ w.x1, w.y1, w.x2, w.y2, UnpackBinaryStyle(w.style) });
        }
        return true;
    }
    case MsgType::Circles: {
        if (static_cast<size_t>(count) * sizeof(WireCircle) != size) {
            error = "Malformed binary 2D circles frame";
            return false;
        }
        if (!isAssetMaster && !checkCap(dst.circles.size(), count, kMaxImported2DCircles, "circle")) return false;
        ReserveGeometrically(dst.circles, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WireCircle w{};
            std::memcpy(&w, data + off, sizeof(w));
            off += sizeof(w);
            if (!std::isfinite(w.centerX) || !std::isfinite(w.centerY) ||
                !std::isfinite(w.radius) || w.radius <= 0.0) {
                error = "Worker sent an invalid 2D circle";
                return false;
            }
            dst.circles.push_back({ w.centerX, w.centerY, w.radius, UnpackBinaryStyle(w.style) });
        }
        return true;
    }
    case MsgType::Arcs: {
        if (static_cast<size_t>(count) * sizeof(WireArc) != size) {
            error = "Malformed binary 2D arcs frame";
            return false;
        }
        if (!isAssetMaster && !checkCap(dst.arcs.size(), count, kMaxImported2DArcs, "arc")) return false;
        ReserveGeometrically(dst.arcs, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WireArc w{};
            std::memcpy(&w, data + off, sizeof(w));
            off += sizeof(w);
            if (!std::isfinite(w.centerX) || !std::isfinite(w.centerY) ||
                !std::isfinite(w.radiusX) || !std::isfinite(w.radiusY) ||
                !std::isfinite(w.rotationRadians) ||
                !std::isfinite(w.startX) || !std::isfinite(w.startY) ||
                !std::isfinite(w.endX) || !std::isfinite(w.endY) ||
                w.radiusX <= 0.0 || w.radiusY <= 0.0) {
                error = "Worker sent an invalid 2D arc";
                return false;
            }
            dst.arcs.push_back({ w.centerX, w.centerY, w.radiusX, w.radiusY, w.rotationRadians,
                w.startX, w.startY, w.endX, w.endY, UnpackBinaryStyle(w.style) });
        }
        return true;
    }
    case MsgType::Ellipses: {
        if (static_cast<size_t>(count) * sizeof(WireEllipse) != size) {
            error = "Malformed binary 2D ellipses frame";
            return false;
        }
        if (!isAssetMaster && !checkCap(dst.ellipses.size(), count, kMaxImported2DEllipses, "ellipse")) return false;
        ReserveGeometrically(dst.ellipses, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WireEllipse w{};
            std::memcpy(&w, data + off, sizeof(w));
            off += sizeof(w);
            if (!std::isfinite(w.centerX) || !std::isfinite(w.centerY) ||
                !std::isfinite(w.radiusX) || !std::isfinite(w.radiusY) ||
                !std::isfinite(w.rotationRadians) || w.radiusX <= 0.0 || w.radiusY <= 0.0) {
                error = "Worker sent an invalid 2D ellipse";
                return false;
            }
            dst.ellipses.push_back({ w.centerX, w.centerY, w.radiusX, w.radiusY,
                w.rotationRadians, UnpackBinaryStyle(w.style) });
        }
        return true;
    }
    case MsgType::Polygons: {
        if (static_cast<size_t>(count) * sizeof(WirePolygon) != size) {
            error = "Malformed binary 2D polygons frame";
            return false;
        }
        if (!isAssetMaster && !checkCap(dst.polygons.size(), count, kMaxImported2DPolygons, "polygon")) return false;
        ReserveGeometrically(dst.polygons, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WirePolygon w{};
            std::memcpy(&w, data + off, sizeof(w));
            off += sizeof(w);
            if (!std::isfinite(w.centerX) || !std::isfinite(w.centerY) ||
                !std::isfinite(w.radius) || !std::isfinite(w.rotationDegrees) ||
                w.radius <= 0.0 || w.segmentCount < 3 || w.segmentCount > kMaxPolygonSegments) {
                error = "Worker sent an invalid 2D polygon";
                return false;
            }
            dst.polygons.push_back({ w.centerX, w.centerY, w.radius, w.segmentCount,
                w.rotationDegrees, UnpackBinaryStyle(w.style) });
        }
        return true;
    }
    case MsgType::Points: {
        if (static_cast<size_t>(count) * sizeof(WirePoint) != size) {
            error = "Malformed binary 2D points frame";
            return false;
        }
        if (!isAssetMaster && !checkCap(dst.points.size(), count, kMaxImported2DPoints, "point")) return false;
        ReserveGeometrically(dst.points, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WirePoint w{};
            std::memcpy(&w, data + off, sizeof(w));
            off += sizeof(w);
            if (!std::isfinite(w.x) || !std::isfinite(w.y)) {
                error = "Worker sent a 2D point with non-finite coordinates";
                return false;
            }
            const float sz = (std::isfinite(w.sizePx) && w.sizePx > 0.0f && w.sizePx <= 200.0f) ? w.sizePx : 5.0f;
            dst.points.push_back({ w.x, w.y, sz, UnpackBinaryStyle(w.style) });
        }
        return true;
    }
    case MsgType::Polylines: {
        if (!isAssetMaster && !checkCap(dst.polylines.size(), count, kMaxImported2DPolylines, "polyline")) return false;
        ReserveGeometrically(dst.polylines, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WirePolylineHeader h{};
            if (!ReadPodFromBuffer(data, size, off, h) ||
                h.pointCount < 2 || h.pointCount > kMaxImported2DPolylinePoints) {
                error = "Worker sent an invalid binary 2D polyline";
                return false;
            }
            const size_t ptBytes = static_cast<size_t>(h.pointCount) * 2 * sizeof(double);
            if (off + ptBytes > size) {
                error = "Truncated binary 2D polyline payload";
                return false;
            }
            ImportedPage2DPolyline pl{};
            pl.points.resize(h.pointCount);
            std::memcpy(pl.points.data(), data + off, ptBytes);
            off += ptBytes;
            for (const auto& pt : pl.points) {
                if (!std::isfinite(pt.x) || !std::isfinite(pt.y)) {
                    error = "Worker sent a 2D polyline with non-finite coordinates";
                    return false;
                }
            }
            pl.isClosed = (h.isClosed != 0u) && pl.points.size() >= 3;
            pl.style = UnpackBinaryStyle(h.style);
            dst.polylines.push_back(std::move(pl));
        }
        return off == size;
    }
    case MsgType::Texts: {
        if (!isAssetMaster && !checkCap(dst.texts.size(), count, kMaxImported2DTexts, "text")) return false;
        ReserveGeometrically(dst.texts, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WireTextHeader h{};
            if (!ReadPodFromBuffer(data, size, off, h) ||
                !std::isfinite(h.x) || !std::isfinite(h.y) ||
                !std::isfinite(h.heightCU) || !std::isfinite(h.rotationRadians) ||
                h.heightCU <= 0.0f || h.justification > 8u ||
                h.textBytes == 0u || h.textBytes > kMaxImported2DTextBytes ||
                off + h.textBytes > size) {
                error = "Worker sent an invalid binary 2D text";
                return false;
            }
            std::string utf8(reinterpret_cast<const char*>(data + off), h.textBytes);
            off += h.textBytes;
            dst.texts.push_back({ h.x, h.y, h.heightCU, h.rotationRadians, h.justification,
                std::move(utf8), UnpackBinaryStyle(h.style) });
        }
        return off == size;
    }
    case MsgType::Leaders: {
        if (!isAssetMaster && !checkCap(dst.leaders.size(), count, kMaxImported2DLeaders, "leader")) return false;
        ReserveGeometrically(dst.leaders, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WireLeaderHeader h{};
            if (!ReadPodFromBuffer(data, size, off, h) ||
                h.pointCount < 2 || h.pointCount > kMaxImported2DPolylinePoints ||
                h.textBytes > kMaxImported2DTextBytes) {
                error = "Worker sent an invalid binary 2D leader";
                return false;
            }
            const size_t ptBytes = static_cast<size_t>(h.pointCount) * 2 * sizeof(double);
            if (off + ptBytes + h.textBytes > size) {
                error = "Truncated binary 2D leader payload";
                return false;
            }
            ImportedPage2DLeader ld{};
            ld.points.resize(h.pointCount);
            std::memcpy(ld.points.data(), data + off, ptBytes);
            off += ptBytes;
            for (const auto& pt : ld.points) {
                if (!std::isfinite(pt.x) || !std::isfinite(pt.y)) {
                    error = "Worker sent a 2D leader with non-finite coordinates";
                    return false;
                }
            }
            if (h.textBytes > 0) {
                ld.textUtf8.assign(reinterpret_cast<const char*>(data + off), h.textBytes);
                off += h.textBytes;
            }
            ld.textHeightCU = (std::isfinite(h.textHeightCU) && h.textHeightCU > 0.0f) ? h.textHeightCU : 3.5f;
            ld.arrowSizeCU = (std::isfinite(h.arrowSizeCU) && h.arrowSizeCU > 0.0f) ? h.arrowSizeCU : 2.5f;
            ld.style = UnpackBinaryStyle(h.style);
            dst.leaders.push_back(std::move(ld));
        }
        return off == size;
    }
    case MsgType::Hatches: {
        if (!isAssetMaster && !checkCap(dst.hatches.size(), count, kMaxImported2DHatches, "hatch")) return false;
        ReserveGeometrically(dst.hatches, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WireHatchHeader h{};
            if (!ReadPodFromBuffer(data, size, off, h) ||
                h.loopCount == 0 || h.loopCount > kMaxImported2DHatchLoops ||
                !std::isfinite(h.originX) || !std::isfinite(h.originY)) {
                error = "Worker sent an invalid binary 2D hatch";
                return false;
            }
            ImportedPage2DHatch hatch{};
            hatch.loops.reserve(h.loopCount);
            size_t totalPts = 0;
            for (uint32_t li = 0; li < h.loopCount; ++li) {
                uint32_t ptCount = 0;
                if (!ReadPodFromBuffer(data, size, off, ptCount)) {
                    error = "Truncated binary 2D hatch loop";
                    return false;
                }
                totalPts += ptCount;
                const size_t ptBytes = static_cast<size_t>(ptCount) * 2 * sizeof(double);
                if (totalPts > kMaxImported2DPolylinePoints || off + ptBytes > size) {
                    error = "Binary 2D hatch exceeds point cap or truncated";
                    return false;
                }
                std::vector<ImportedPage2DPoint> pts(ptCount);
                if (ptCount > 0) std::memcpy(pts.data(), data + off, ptBytes);
                off += ptBytes;
                for (const auto& pt : pts) {
                    if (!std::isfinite(pt.x) || !std::isfinite(pt.y)) {
                        error = "Worker sent a 2D hatch with non-finite coordinates";
                        return false;
                    }
                }
                if (ptCount >= 3) hatch.loops.push_back(std::move(pts));
            }
            if (hatch.loops.empty()) continue;
            hatch.originX = h.originX;
            hatch.originY = h.originY;
            hatch.pattern = static_cast<uint16_t>(h.pattern <= 7u ? h.pattern : 1u);
            hatch.patternScale = (std::isfinite(h.patternScale) && h.patternScale > 1.0e-5f) ? h.patternScale : 1.0f;
            hatch.patternAngleDeg = std::isfinite(h.patternAngleDeg) ? h.patternAngleDeg : 0.0f;
            hatch.style = UnpackBinaryStyle(h.style);
            dst.hatches.push_back(std::move(hatch));
        }
        return off == size;
    }
    case MsgType::Nurbs: {
        if (!isAssetMaster && !checkCap(dst.nurbs.size(), count, kMaxImported2DNurbs, "NURBS")) return false;
        ReserveGeometrically(dst.nurbs, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WireNurbsHeader h{};
            if (!ReadPodFromBuffer(data, size, off, h) ||
                h.cpCount < 2 || h.cpCount > kMaxImported2DNurbsControlPoints ||
                h.knotCount > kMaxImported2DNurbsControlPoints + 32) {
                error = "Worker sent an invalid binary 2D NURBS";
                return false;
            }
            const size_t cpBytes = static_cast<size_t>(h.cpCount) * 3 * sizeof(double);
            const size_t kBytes = static_cast<size_t>(h.knotCount) * sizeof(double);
            if (off + cpBytes + kBytes > size) {
                error = "Truncated binary 2D NURBS payload";
                return false;
            }
            ImportedPage2DNurbs curve{};
            curve.controlPoints.resize(h.cpCount);
            std::memcpy(curve.controlPoints.data(), data + off, cpBytes);
            off += cpBytes;
            for (auto& cp : curve.controlPoints) {
                if (!std::isfinite(cp.x) || !std::isfinite(cp.y) || !std::isfinite(cp.weight)) {
                    error = "Worker sent a 2D NURBS with non-finite control point";
                    return false;
                }
                if (cp.weight <= 0.0) cp.weight = 1.0;
            }
            if (h.knotCount > 0) {
                curve.knots.resize(h.knotCount);
                std::memcpy(curve.knots.data(), data + off, kBytes);
                off += kBytes;
                for (double k : curve.knots) {
                    if (!std::isfinite(k)) {
                        error = "Worker sent a 2D NURBS with non-finite knot";
                        return false;
                    }
                }
            }
            curve.degree = static_cast<uint8_t>((h.degree >= 1u && h.degree <= 7u) ? h.degree : 3u);
            curve.isClosed = h.isClosed != 0u;
            curve.style = UnpackBinaryStyle(h.style);
            dst.nurbs.push_back(std::move(curve));
        }
        return off == size;
    }
    case MsgType::Dimensions: {
        if (!isAssetMaster && !checkCap(dst.dimensions.size(), count, kMaxImported2DDimensions, "dimension")) return false;
        ReserveGeometrically(dst.dimensions, count);
        size_t off = 0;
        for (uint32_t i = 0; i < count; ++i) {
            WireDimensionHeader h{};
            if (!ReadPodFromBuffer(data, size, off, h) ||
                !std::isfinite(h.p1X) || !std::isfinite(h.p1Y) ||
                !std::isfinite(h.p2X) || !std::isfinite(h.p2Y) ||
                !std::isfinite(h.dimLineX) || !std::isfinite(h.dimLineY) ||
                h.kind > 3u || h.textBytes > kMaxImported2DTextBytes ||
                off + h.textBytes > size) {
                error = "Worker sent an invalid binary 2D dimension";
                return false;
            }
            ImportedPage2DDimension dim{};
            dim.p1X = h.p1X; dim.p1Y = h.p1Y;
            dim.p2X = h.p2X; dim.p2Y = h.p2Y;
            dim.dimLineX = h.dimLineX; dim.dimLineY = h.dimLineY;
            dim.textHeightCU = (std::isfinite(h.textHeightCU) && h.textHeightCU > 0.0f) ? h.textHeightCU : 3.5f;
            dim.arrowSizeCU = (std::isfinite(h.arrowSizeCU) && h.arrowSizeCU > 0.0f) ? h.arrowSizeCU : 2.5f;
            dim.kind = static_cast<uint8_t>(h.kind);
            if (h.textBytes > 0) {
                dim.textOverrideUtf8.assign(reinterpret_cast<const char*>(data + off), h.textBytes);
                off += h.textBytes;
            }
            dim.style = UnpackBinaryStyle(h.style);
            dst.dimensions.push_back(std::move(dim));
        }
        return off == size;
    }
    default:
        error = "Worker sent an unknown binary 2D geometry frame type";
        return false;
    }
}

bool DecodeBinaryLayersFrame(uint32_t count, const uint8_t* data, size_t size,
    ImportedPage2DContent& content, std::string& error) {
    using namespace ExtensionBinaryIPC;
    if (content.layers.size() + count > kMaxImported2DLayers) {
        error = "Worker exceeded the 2D layer cap";
        return false;
    }
    ReserveGeometrically(content.layers, count);
    size_t off = 0;
    for (uint32_t i = 0; i < count; ++i) {
        WireLayerHeader h{};
        if (!ReadPodFromBuffer(data, size, off, h) ||
            h.layerKey == 0u || h.nameBytes == 0u || h.nameBytes > 256u ||
            off + h.nameBytes > size) {
            error = "Worker sent an invalid binary 2D layer";
            return false;
        }
        ImportedPage2DLayer layer{};
        layer.key = h.layerKey;
        const size_t clampedName = (std::min<size_t>)(h.nameBytes, 63u);
        layer.nameUtf8.assign(reinterpret_cast<const char*>(data + off), clampedName);
        off += h.nameBytes;
        layer.colorABGR = h.colorABGR | 0xFF000000u;
        layer.isVisible = (h.flags & 1u) != 0u;
        layer.isLocked = (h.flags & 2u) != 0u;
        const uint32_t lt = (h.flags >> 8) & 0x7u;
        layer.lineType = static_cast<uint8_t>(lt <= 6u ? lt : 0u);
        const uint32_t tm = (h.flags >> 12) & 0x3u;
        layer.printThicknessMode = static_cast<uint8_t>(tm <= 2u ? tm : 2u);
        layer.printThickness = (std::isfinite(h.printThickness) && h.printThickness > 0.0f &&
                                h.printThickness <= 1000.0f) ? h.printThickness : 0.25f;
        content.layers.push_back(std::move(layer));
    }
    return off == size;
}

bool DecodeBinaryAssetInsertsFrame(uint32_t count, const uint8_t* data, size_t size,
    ImportedPage2DContent& content, std::string& error) {
    using namespace ExtensionBinaryIPC;
    if (static_cast<size_t>(count) * sizeof(WireAssetInsert) != size) {
        error = "Malformed binary 2D asset inserts frame";
        return false;
    }
    if (content.assetInserts.size() + count > kMaxImported2DAssetInserts) {
        error = "Worker exceeded the 2D asset insert cap";
        return false;
    }
    ReserveGeometrically(content.assetInserts, count);
    size_t off = 0;
    for (uint32_t i = 0; i < count; ++i) {
        WireAssetInsert w{};
        std::memcpy(&w, data + off, sizeof(w));
        off += sizeof(w);
        if (!std::isfinite(w.x) || !std::isfinite(w.y) ||
            !std::isfinite(w.scaleX) || !std::isfinite(w.scaleY) ||
            !std::isfinite(w.rotationDegrees) ||
            std::abs(w.scaleX) < 1.0e-9 || std::abs(w.scaleX) > 1.0e9 ||
            std::abs(w.scaleY) < 1.0e-9 || std::abs(w.scaleY) > 1.0e9) {
            error = "Worker sent an asset insert with invalid coords / scale / rotation";
            return false;
        }
        content.assetInserts.push_back({ w.assetKey, w.x, w.y, w.scaleX, w.scaleY, w.rotationDegrees });
    }
    return true;
}

size_t CountAssetMasters(const ImportedAsset2DDefinition& def) {
    return def.lines.size() + def.texts.size() + def.polygons.size() + def.polylines.size() +
           def.circles.size() + def.arcs.size() + def.ellipses.size() + def.points.size() +
           def.leaders.size() + def.hatches.size() + def.nurbs.size() + def.dimensions.size();
}

} // anonymous namespace

std::wstring PromptForStdFilePath() {
    return ShowOpenStdDialog();
}

std::wstring PromptForDxfFilePath() {
    return ShowOpenDxfDialog();
}

bool QueueImportStdCommand(DATASETTAB* tab) {
    if (!tab || !tab->todoCPUQueue) return false;

    const std::wstring path = ShowOpenStdDialog();
    if (path.empty()) return false;
    return QueueImportStdFile(tab, path);
}

bool QueueImportStdFile(DATASETTAB* tab, const std::wstring& stdFilePath) {
    if (!tab || !tab->todoCPUQueue || stdFilePath.empty()) return false;

    ACTION_DETAILS request{};
    request.actionType = ACTION_TYPE::IMPORT_STD_FILE;
    request.source = INPUT_SOURCE::SYSTEM;
    request.objectId = reinterpret_cast<uint64_t>(new std::wstring(stdFilePath));
    request.timestamp = GetTickCount64();
    tab->todoCPUQueue->push(request);
    return true;
}

bool QueueImportDxfCommand(DATASETTAB* tab) {
    if (!tab || !tab->todoCPUQueue) return false;

    // Import policy: DXF content lands in the currently open Page2D only.
    // Refuse before showing the file dialog when none is open. The
    // engineering thread re-checks at materialization time.
    if (!Cad2DIsActivePage2D(*tab)) {
        MessageBoxW(FirstWindowHandleForDialogs(),
            L"Open a Page2D first: the DXF content is imported into the currently open Page2D.",
            L"DXF import", MB_OK | MB_ICONINFORMATION);
        return false;
    }

    const std::wstring path = ShowOpenDxfDialog();
    if (path.empty()) return false;
    return QueueImportDxfFile(tab, path);
}

bool QueueImportDxfFile(DATASETTAB* tab, const std::wstring& dxfFilePath) {
    if (!tab || !tab->todoCPUQueue || dxfFilePath.empty()) return false;

    ACTION_DETAILS request{};
    request.actionType = ACTION_TYPE::IMPORT_DXF_FILE;
    request.source = INPUT_SOURCE::SYSTEM;
    request.objectId = reinterpret_cast<uint64_t>(new std::wstring(dxfFilePath));
    request.timestamp = GetTickCount64();
    tab->todoCPUQueue->push(request);
    return true;
}

void ReleaseQueuedImportPath(uint64_t payloadId) {
    delete reinterpret_cast<std::wstring*>(payloadId);
}

ImportedStructuralModel* RunQueuedStdImport(uint64_t payloadId, std::string& error) {
    std::unique_ptr<std::wstring> path(reinterpret_cast<std::wstring*>(payloadId));
    if (!path || path->empty()) {
        error = "Import request carried no file path";
        return nullptr;
    }

    WorkerProcess worker;
    if (!SpawnImportWorker(worker, kStdImporter, error)) return nullptr;
    if (!SendImportRequest(worker, *path, error)) return nullptr;

    auto model = std::make_unique<ImportedStructuralModel>();
    model->sourceFile = *path;
    std::unordered_set<uint32_t> seenNodeIds;
    const ULONGLONG deadlineTick = GetTickCount64() + kImportTimeoutMs;

    bool resultReceived = false;
    std::vector<uint8_t> payload;
    while (!resultReceived) {
        uint8_t prefix[4] = {};
        if (!ReadExact(worker, prefix, sizeof(prefix), deadlineTick, error)) break;
        const uint32_t length = (uint32_t)prefix[0] | ((uint32_t)prefix[1] << 8) |
                                ((uint32_t)prefix[2] << 16) | ((uint32_t)prefix[3] << 24);
        if (length == 0 || length > kMaxMessageBytes) {
            error = "Worker sent an out-of-range message length";
            break;
        }
        payload.resize(length);
        if (!ReadExact(worker, payload.data(), length, deadlineTick, error)) break;

        vishwakarma::extension::v1::WorkerToHost message;
        if (!message.ParseFromArray(payload.data(), (int)length)) {
            error = "Worker sent an unparseable message";
            break;
        }

        switch (message.msg_case()) {
        case vishwakarma::extension::v1::WorkerToHost::kCreateGeometryBatch:
            if (!AppendValidatedBatch(message.create_geometry_batch(), *model, seenNodeIds, error)) {
                resultReceived = false;
            } else {
                continue;
            }
            break;
        case vishwakarma::extension::v1::WorkerToHost::kLog:
            std::cout << "[std-importer] "
                      << message.log().text().substr(0, 2000) << "\n";
            continue;
        case vishwakarma::extension::v1::WorkerToHost::kResult:
            if (!message.result().success()) {
                error = "Import failed: " + message.result().error().substr(0, 2000);
            } else {
                resultReceived = true;
            }
            break;
        default:
            error = "Worker sent an unknown message type";
            break;
        }
        if (!resultReceived) break; // Any validation failure or worker-reported error.
    }

    if (!resultReceived) {
        const std::string stderrTail = TailOfStderrLog(kStdImporter);
        if (!stderrTail.empty()) error += "\n\nWorker stderr:\n" + stderrTail;
        WriteImportResultMarker(kStdImporter, "FAILED: " + error.substr(0, 500));
        return nullptr; // WorkerProcess destructor terminates the worker.
    }

    // The sandbox boundary ends at this validation: members must reference
    // nodes that actually arrived, no matter what the worker claimed.
    std::vector<ImportedMember> validMembers;
    validMembers.reserve(model->members.size());
    for (const ImportedMember& member : model->members) {
        if (seenNodeIds.count(member.startNodeId) && seenNodeIds.count(member.endNodeId)) {
            validMembers.push_back(member);
        }
    }
    model->members = std::move(validMembers);

    WriteImportResultMarker(kStdImporter, "OK: " + std::to_string(model->nodes.size()) + " nodes, " +
                            std::to_string(model->members.size()) + " members from " + Utf8FromWide(*path));
    std::cout << "[std-importer] Validated " << model->nodes.size() << " nodes and "
              << model->members.size() << " members from " << Utf8FromWide(*path) << std::endl;
    return model.release();
}

ImportedPage2DContent* RunQueuedDxfImport(uint64_t payloadId, std::string& error) {
    using namespace ExtensionBinaryIPC;

    std::unique_ptr<std::wstring> path(reinterpret_cast<std::wstring*>(payloadId));
    if (!path || path->empty()) {
        error = "Import request carried no file path";
        WriteImportResultMarker(kDxfImporter, "FAILED: " + error);
        return nullptr;
    }

    HANDLE fileHandle = CreateFileW(path->c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (fileHandle == INVALID_HANDLE_VALUE) {
        error = "Could not open file: " + Utf8FromWide(*path);
        WriteImportResultMarker(kDxfImporter, "FAILED: " + error.substr(0, 500));
        return nullptr;
    }
    LARGE_INTEGER fileSizeLi{};
    if (!GetFileSizeEx(fileHandle, &fileSizeLi) || fileSizeLi.QuadPart < 0 ||
        static_cast<uint64_t>(fileSizeLi.QuadPart) > kMaxDxfFileBytes) {
        CloseHandle(fileHandle);
        error = "File exceeds the " + std::to_string(kMaxDxfFileBytes >> 20) + " MiB import limit";
        WriteImportResultMarker(kDxfImporter, "FAILED: " + error.substr(0, 500));
        return nullptr;
    }
    const uint64_t totalFileBytes = static_cast<uint64_t>(fileSizeLi.QuadPart);

    WorkerProcess worker;
    if (!SpawnImportWorker(worker, kDxfImporter, error)) {
        CloseHandle(fileHandle);
        WriteImportResultMarker(kDxfImporter, "FAILED: " + error.substr(0, 500));
        return nullptr;
    }

    // Full-duplex concurrent streaming: sender thread feeds raw 4 MiB file reads straight
    // into worker stdin (zero protobuf wrapping) while this thread concurrently reads and
    // validates packed binary POD geometry frames from worker stdout.
    const std::string fileNameUtf8 = Utf8FromWide(std::filesystem::path(*path).filename().wstring());
    HANDLE stdinPipe = worker.stdinWrite;
    worker.stdinWrite = nullptr; // Ownership transferred to senderThread (closes on EOF).
    std::atomic<bool> stopSender{ false };
    std::string senderError;

    std::thread senderThread([fileHandle, stdinPipe, fileNameUtf8, totalFileBytes, &stopSender, &senderError]() {
        auto writeBuf = [&](const void* ptr, size_t len) -> bool {
            const uint8_t* p = static_cast<const uint8_t*>(ptr);
            size_t rem = len;
            while (rem > 0 && !stopSender.load(std::memory_order_relaxed)) {
                DWORD written = 0;
                const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(rem, 4 * 1024 * 1024));
                if (!WriteFile(stdinPipe, p, chunk, &written, nullptr) || written == 0) {
                    senderError = "Worker closed stdin pipe while receiving file stream";
                    return false;
                }
                p += written;
                rem -= written;
            }
            return rem == 0;
        };

        HostStreamHeader hdr{ kHostStreamMagic, kProtocolVersion, static_cast<uint32_t>(fileNameUtf8.size()) };
        bool ok = writeBuf(&hdr, sizeof(hdr)) &&
                  (fileNameUtf8.empty() || writeBuf(fileNameUtf8.data(), fileNameUtf8.size())) &&
                  writeBuf(&totalFileBytes, sizeof(totalFileBytes));

        if (ok) {
            std::vector<uint8_t> ioBuf(kStreamChunkBytes);
            while (!stopSender.load(std::memory_order_relaxed)) {
                DWORD got = 0;
                if (!ReadFile(fileHandle, ioBuf.data(), static_cast<DWORD>(ioBuf.size()), &got, nullptr)) {
                    senderError = "ReadFile failed while streaming DXF to worker";
                    ok = false;
                    break;
                }
                if (got == 0) break; // Clean EOF.
                if (!writeBuf(ioBuf.data(), got)) {
                    ok = false;
                    break;
                }
            }
        }
        CloseHandle(fileHandle);
        CloseHandle(stdinPipe); // Signals EOF on worker stdin.
    });

    auto content = std::make_unique<ImportedPage2DContent>();
    content->sourceFile = *path;
    const ULONGLONG extraTimeoutMs = (totalFileBytes >> 20) * 500ull; // +0.5s per MiB
    const ULONGLONG timeoutMs = (std::min<ULONGLONG>)(kImportTimeoutMs + extraTimeoutMs, kMaxImportTimeoutMs);
    const ULONGLONG deadlineTick = GetTickCount64() + timeoutMs;

    bool resultReceived = false;
    std::vector<uint8_t> payload;
    while (!resultReceived) {
        BinaryFrameHeader frame{};
        if (!ReadExact(worker, reinterpret_cast<uint8_t*>(&frame), sizeof(frame), deadlineTick, error)) break;
        if (frame.payloadBytes > kMaxFramePayload) {
            error = "Worker sent an out-of-range binary frame size";
            break;
        }
        payload.resize(frame.payloadBytes);
        if (frame.payloadBytes > 0 &&
            !ReadExact(worker, payload.data(), frame.payloadBytes, deadlineTick, error)) {
            break;
        }

        const bool isAssetMaster = (frame.msgType & kAssetMasterFlag) != 0u;
        const auto msgType = static_cast<MsgType>(frame.msgType & ~kAssetMasterFlag);

        if (isAssetMaster) {
            if (content->assetDefinitions.empty()) {
                error = "Worker sent asset master geometry before AssetDefinitionBegin";
                break;
            }
            auto& activeDef = content->assetDefinitions.back();
            if (!DecodeBinaryGeometryFrame(msgType, frame.recordCount, payload.data(), payload.size(),
                    true, activeDef, error)) {
                break;
            }
            if (CountAssetMasters(activeDef) > kMaxImported2DAssetMasters) {
                error = "Worker exceeded the per-definition asset master cap";
                break;
            }
            continue;
        }

        switch (msgType) {
        case MsgType::Layers:
            if (!DecodeBinaryLayersFrame(frame.recordCount, payload.data(), payload.size(), *content, error)) break;
            continue;
        case MsgType::Lines:
        case MsgType::Circles:
        case MsgType::Arcs:
        case MsgType::Ellipses:
        case MsgType::Polygons:
        case MsgType::Points:
        case MsgType::Polylines:
        case MsgType::Texts:
        case MsgType::Leaders:
        case MsgType::Hatches:
        case MsgType::Nurbs:
        case MsgType::Dimensions:
            if (!DecodeBinaryGeometryFrame(msgType, frame.recordCount, payload.data(), payload.size(),
                    false, *content, error)) break;
            continue;
        case MsgType::AssetDefinitionBegin: {
            if (payload.size() != sizeof(WireAssetDefBegin)) {
                error = "Malformed AssetDefinitionBegin frame";
                break;
            }
            if (content->assetDefinitions.size() >= kMaxImported2DAssetDefinitions) {
                error = "Worker exceeded the 2D asset definition cap";
                break;
            }
            WireAssetDefBegin defHdr{};
            std::memcpy(&defHdr, payload.data(), sizeof(defHdr));
            if (!std::isfinite(defHdr.baseX) || !std::isfinite(defHdr.baseY)) {
                error = "Worker sent an asset definition with a non-finite base point";
                break;
            }
            ImportedAsset2DDefinition def{};
            def.key = defHdr.assetKey;
            def.baseX = defHdr.baseX;
            def.baseY = defHdr.baseY;
            content->assetDefinitions.push_back(std::move(def));
            continue;
        }
        case MsgType::AssetInserts:
            if (!DecodeBinaryAssetInsertsFrame(frame.recordCount, payload.data(), payload.size(), *content, error)) break;
            continue;
        case MsgType::RecenterOffset: {
            if (payload.size() != sizeof(WireRecenterOffset)) {
                error = "Malformed RecenterOffset frame";
                break;
            }
            WireRecenterOffset off{};
            std::memcpy(&off, payload.data(), sizeof(off));
            if (!std::isfinite(off.dx) || !std::isfinite(off.dy)) {
                error = "Worker sent a non-finite recenter offset";
                break;
            }
            content->recenterX = off.dx;
            content->recenterY = off.dy;
            continue;
        }
        case MsgType::Log: {
            const size_t logLen = (std::min<size_t>)(payload.size(), 2000u);
            std::cout << kDxfImporter.logTag << " "
                      << std::string_view(reinterpret_cast<const char*>(payload.data()), logLen) << "\n";
            continue;
        }
        case MsgType::Result: {
            if (payload.size() < sizeof(WireResultHeader)) {
                error = "Malformed binary Result frame";
                break;
            }
            WireResultHeader rh{};
            std::memcpy(&rh, payload.data(), sizeof(rh));
            if (rh.success == 0u) {
                const size_t errLen = (std::min<size_t>)(rh.errorBytes, payload.size() - sizeof(rh));
                const std::string msg(reinterpret_cast<const char*>(payload.data() + sizeof(rh)),
                    (std::min<size_t>)(errLen, 2000u));
                error = "Import failed: " + msg;
            } else {
                resultReceived = true;
            }
            break;
        }
        default:
            error = "Worker sent an unknown binary message type";
            break;
        }
        if (!resultReceived) break;
    }

    stopSender.store(true, std::memory_order_relaxed);
    if (!resultReceived && worker.process.hProcess) {
        // Terminate worker first so senderThread's WriteFile unblocks immediately on error.
        TerminateProcess(worker.process.hProcess, 1);
    }
    if (senderThread.joinable()) senderThread.join();

    if (!resultReceived) {
        if (error.empty() && !senderError.empty()) error = senderError;
        const std::string stderrTail = TailOfStderrLog(kDxfImporter);
        if (!stderrTail.empty()) error += "\n\nWorker stderr:\n" + stderrTail;
        WriteImportResultMarker(kDxfImporter, "FAILED: " + error.substr(0, 500));
        return nullptr;
    }

    // Drop any empty definitions and enforce the sandbox boundary on insert keys.
    std::unordered_set<uint32_t> definedKeys;
    definedKeys.reserve(content->assetDefinitions.size());
    for (const ImportedAsset2DDefinition& definition : content->assetDefinitions) {
        if (CountAssetMasters(definition) > 0) definedKeys.insert(definition.key);
    }
    std::vector<ImportedAsset2DInsert> validInserts;
    validInserts.reserve(content->assetInserts.size());
    for (const ImportedAsset2DInsert& insert : content->assetInserts) {
        if (definedKeys.count(insert.key)) validInserts.push_back(insert);
    }
    content->assetInserts = std::move(validInserts);

    const size_t total = content->lines.size() + content->texts.size() +
                         content->polygons.size() + content->polylines.size() +
                         content->circles.size() + content->arcs.size() +
                         content->ellipses.size() + content->points.size() +
                         content->leaders.size() + content->hatches.size() +
                         content->nurbs.size() + content->dimensions.size();
    WriteImportResultMarker(kDxfImporter, "OK: " + std::to_string(content->layers.size()) + " layers, " +
                            std::to_string(content->lines.size()) + " lines, " +
                            std::to_string(content->texts.size()) + " texts, " +
                            std::to_string(content->polygons.size()) + " polygons, " +
                            std::to_string(content->polylines.size()) + " polylines, " +
                            std::to_string(content->circles.size()) + " circles, " +
                            std::to_string(content->arcs.size()) + " arcs, " +
                            std::to_string(content->ellipses.size()) + " ellipses, " +
                            std::to_string(content->points.size()) + " points, " +
                            std::to_string(content->leaders.size()) + " leaders, " +
                            std::to_string(content->hatches.size()) + " hatches, " +
                            std::to_string(content->nurbs.size()) + " nurbs, " +
                            std::to_string(content->dimensions.size()) + " dimensions, " +
                            std::to_string(content->assetDefinitions.size()) + " assets (" +
                            std::to_string(content->assetInserts.size()) + " inserts) from " +
                            Utf8FromWide(*path));
    std::cout << kDxfImporter.logTag << " Validated " << total << " Page2D elements, "
              << content->layers.size() << " layers, "
              << content->assetDefinitions.size() << " asset definitions and "
              << content->assetInserts.size() << " inserts from "
              << Utf8FromWide(*path) << std::endl;
    return content.release();
}

} // namespace ExtensionCommunications
