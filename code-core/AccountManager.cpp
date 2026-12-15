// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// Installation + session Ed448 identity keys. See AccountManager.h for the design.
// Compiled into both Vishwakarma.exe and VishwakarmaSetup.exe (VISHWAKARMA_INSTALLER).

#include "AccountManager.h"

#include <winsock2.h>
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>

#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

#include <wolfssl/options.h>
#include <wolfssl/wolfcrypt/wc_port.h>
#include <wolfssl/wolfcrypt/ed448.h>
#include <wolfssl/wolfcrypt/asn_public.h>
#include <wolfssl/wolfcrypt/coding.h>
#include <wolfssl/wolfcrypt/random.h>
#include <wolfssl/wolfcrypt/misc.h>

namespace fs = std::filesystem;

namespace {

// %LOCALAPPDATA%\Mission Vishwakarma\Credentials : same base folder as SoftwareUpdate.cpp.
fs::path CredentialsDir() {
    PWSTR p = nullptr;
    fs::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) result = p;
    if (p) CoTaskMemFree(p);
    return result / L"Mission Vishwakarma" / L"Credentials";
}

fs::path InstallationKeyPath() { return CredentialsDir() / L"InstallationKey.pem"; }
fs::path InstallationPubPath() { return CredentialsDir() / L"InstallationKey.pub"; }

std::string Base64Encode(const byte* data, word32 size) {
    word32 outLen = 4 * ((size + 2) / 3) + 1;
    std::string out(outLen, '\0');
    if (Base64_Encode_NoNl(data, size, (byte*)out.data(), &outLen) != 0) return "";
    out.resize(outLen);
    return out;
}

// In-memory state, initialized once per process by InitializeOnLaunch().
std::mutex g_mutex;
ed448_key g_installationKey{};
bool g_hasInstallationKey = false;
ed448_key g_sessionKey{}; // Per-launch private key, never persisted.
bool g_hasSessionKey = false;
std::string g_installationPublicB64;
std::string g_sessionPublicB64;
std::string g_sessionSignatureB64;

bool GenerateEd448(ed448_key& key) {
    WC_RNG rng{};
    if (wc_InitRng(&rng) != 0) return false;
    bool ok = wc_ed448_init(&key) == 0 &&
              wc_ed448_make_key(&rng, ED448_KEY_SIZE, &key) == 0;
    wc_FreeRng(&rng);
    if (!ok) wc_ed448_free(&key);
    return ok;
}

bool RawPublicKeyBase64(const ed448_key& key, std::string& out) {
    byte raw[ED448_PUB_KEY_SIZE]{};
    word32 rawLen = sizeof(raw);
    if (wc_ed448_export_public(&key, raw, &rawLen) != 0 || rawLen != ED448_PUB_KEY_SIZE)
        return false;
    out = Base64Encode(raw, rawLen);
    return !out.empty();
}

// Pure RFC 8032 Ed448 signature (empty context) over message, base64 encoded. Empty on failure.
std::string SignBase64(ed448_key& key, const byte* msg, word32 msgLen) {
    byte sig[ED448_SIG_SIZE]{};
    word32 sigLen = sizeof(sig);
    if (wc_ed448_sign_msg(msg, msgLen, sig, &sigLen, &key, nullptr, 0) != 0 ||
        sigLen != ED448_SIG_SIZE)
        return "";
    return Base64Encode(sig, sigLen);
}

bool LoadInstallationKeyFromDisk(ed448_key& key) {
    std::ifstream f(InstallationKeyPath(), std::ios::binary);
    if (!f) return false;
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (pem.empty()) return false;

    byte der[512]{};
    int derLen = wc_KeyPemToDer((const unsigned char*)pem.data(), (int)pem.size(),
                                der, (int)sizeof(der), nullptr);
    wc_ForceZero(pem.data(), (word32)pem.size());
    if (derLen <= 0) {
        wc_ForceZero(der, sizeof(der));
        return false;
    }

    bool ok = false;
    if (wc_ed448_init(&key) == 0) {
        word32 idx = 0;
        if (wc_Ed448PrivateKeyDecode(der, &idx, &key, (word32)derLen) == 0) {
            if (!key.pubKeySet) {
                byte pub[ED448_PUB_KEY_SIZE]{};
                ok = wc_ed448_make_public(&key, pub, sizeof(pub)) == 0;
            } else {
                ok = true;
            }
        }
        if (!ok) wc_ed448_free(&key);
    }
    wc_ForceZero(der, sizeof(der));
    return ok;
}

bool WritePemToFile(const fs::path& path, bool isPrivate, const ed448_key& key) {
    byte der[512]{};
    int derLen = isPrivate
        ? wc_Ed448PrivateKeyToDer(&key, der, (word32)sizeof(der))
        : wc_Ed448PublicKeyToDer(&key, der, (word32)sizeof(der), 1);
    if (derLen <= 0) {
        wc_ForceZero(der, sizeof(der));
        return false;
    }

    byte pem[1024]{};
    int pemLen = wc_DerToPem(der, (word32)derLen, pem, (word32)sizeof(pem),
                             isPrivate ? PKCS8_PRIVATEKEY_TYPE : PUBLICKEY_TYPE);
    wc_ForceZero(der, sizeof(der));
    if (pemLen <= 0) {
        wc_ForceZero(pem, sizeof(pem));
        return false;
    }

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    bool ok = static_cast<bool>(f);
    if (ok) {
        f.write((const char*)pem, pemLen);
        ok = f.good();
    }
    wc_ForceZero(pem, sizeof(pem));
    return ok;
}

// Loads the installation key, generating and persisting a new pair when missing/corrupt
// (or when upgrading from a legacy Ed25519 InstallationKey.pem).
// Caller must hold g_mutex.
bool EnsureInstallationKeyLocked() {
    if (g_hasInstallationKey) return true;
    static bool s_wcInited = (wolfCrypt_Init() == 0);
    if (!s_wcInited) return false;
    if (LoadInstallationKeyFromDisk(g_installationKey)) {
        g_hasInstallationKey = true;
    } else {
        ed448_key key{};
        if (!GenerateEd448(key)) return false;
        std::error_code ec;
        fs::create_directories(CredentialsDir(), ec);
        if (!WritePemToFile(InstallationKeyPath(), true, key)) {
            wc_ed448_free(&key);
            return false;
        }
        WritePemToFile(InstallationPubPath(), false, key); // Convenience copy, best effort.
        g_installationKey = key;
        g_hasInstallationKey = true;
    }
    if (g_installationPublicB64.empty())
        RawPublicKeyBase64(g_installationKey, g_installationPublicB64);
    return !g_installationPublicB64.empty();
}

} // namespace

namespace AccountManager {

bool EnsureInstallationKey() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return EnsureInstallationKeyLocked();
}

bool InitializeOnLaunch() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!EnsureInstallationKeyLocked()) return false;
    if (g_hasSessionKey) return true; // Already initialized this launch.

    ed448_key session{};
    if (!GenerateEd448(session)) return false;

    byte sessionRaw[ED448_PUB_KEY_SIZE]{};
    word32 sessionRawLen = sizeof(sessionRaw);
    if (wc_ed448_export_public(&session, sessionRaw, &sessionRawLen) != 0 ||
        sessionRawLen != ED448_PUB_KEY_SIZE) {
        wc_ed448_free(&session);
        return false;
    }
    std::string signature = SignBase64(g_installationKey, sessionRaw, sessionRawLen);
    if (signature.empty()) {
        wc_ed448_free(&session);
        return false;
    }
    g_sessionKey = session;
    g_hasSessionKey = true;
    g_sessionPublicB64 = Base64Encode(sessionRaw, sessionRawLen);
    g_sessionSignatureB64 = signature;
    return true;
}

std::string InstallationPublicKeyBase64() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_installationPublicB64;
}

std::string SessionPublicKeyBase64() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_sessionPublicB64;
}

std::string SessionKeySignatureBase64() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_sessionSignatureB64;
}

std::string SignWithSessionKey(const std::string& message) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_hasSessionKey) return "";
    return SignBase64(g_sessionKey, (const byte*)message.data(), (word32)message.size());
}

} // namespace AccountManager
