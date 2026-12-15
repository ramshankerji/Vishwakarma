// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// Native Ed448 release manifest signing tool built against statically linked wolfSSL/wolfCrypt.
// Eliminates any openssl.exe / Perl requirement in GenerateRelease.ps1 and offline key generation.
//
// Usage:
//   ManifestSignTool.exe keygen --out-key <key.pem> --out-pub <pub.pem> --pass-env <ENV_VAR>
//   ManifestSignTool.exe sign   --key <key.pem> [--pass-env <ENV_VAR>] --in <file> --out <file.sig>
//   ManifestSignTool.exe verify --pub <pub.pem> --in <file> --sig <file.sig>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <wolfssl/options.h>
#include <wolfssl/wolfcrypt/wc_port.h>
#include <wolfssl/wolfcrypt/ed448.h>
#include <wolfssl/wolfcrypt/asn_public.h>
#include <wolfssl/wolfcrypt/oid_sum.h>
#include <wolfssl/wolfcrypt/random.h>
#include <wolfssl/wolfcrypt/misc.h>

namespace {

// OWASP 2023+ PBKDF2-HMAC-SHA256 iteration recommendation for encrypted PKCS#8 keys.
constexpr int kPkcs8Iterations = 600000;

bool ReadFileBytes(const std::string& path, std::vector<byte>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool WriteFileBytes(const std::string& path, const byte* data, size_t size) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    return f.good();
}

bool ReadEnvVar(const std::string& name, std::string& out) {
    if (name.empty()) return false;
    char* val = nullptr;
    size_t len = 0;
    if (_dupenv_s(&val, &len, name.c_str()) != 0 || !val) return false;
    out.assign(val);
    wc_ForceZero(val, static_cast<word32>(len));
    free(val);
    return !out.empty();
}

void PrintUsage() {
    fprintf(stderr,
        "Usage:\n"
        "  ManifestSignTool keygen --out-key <key.pem> --out-pub <pub.pem> --pass-env <ENV_VAR>\n"
        "  ManifestSignTool sign   --key <key.pem> [--pass-env <ENV_VAR>] --in <file> --out <file.sig>\n"
        "  ManifestSignTool verify --pub <pub.pem> --in <file> --sig <file.sig>\n");
}

std::string GetArg(int argc, char** argv, const char* flag) {
    for (int i = 2; i + 1 < argc; i++) {
        if (strcmp(argv[i], flag) == 0) return argv[i + 1];
    }
    return "";
}

int CmdKeygen(int argc, char** argv) {
    std::string outKey = GetArg(argc, argv, "--out-key");
    std::string outPub = GetArg(argc, argv, "--out-pub");
    std::string passEnv = GetArg(argc, argv, "--pass-env");
    if (outKey.empty() || outPub.empty() || passEnv.empty()) {
        PrintUsage();
        return 2;
    }

    std::string password;
    if (!ReadEnvVar(passEnv, password)) {
        fprintf(stderr, "Error: environment variable '%s' is unset or empty.\n", passEnv.c_str());
        return 1;
    }

    WC_RNG rng{};
    ed448_key key{};
    int rc = 1;
    byte privDer[512]{};
    byte encDer[1024]{};
    byte encPem[2048]{};
    byte pubDer[256]{};
    byte pubPem[512]{};
    byte salt[16]{};

    do {
        if (wc_InitRng(&rng) != 0) {
            fprintf(stderr, "Error: wc_InitRng failed.\n");
            break;
        }
        if (wc_ed448_init(&key) != 0 ||
            wc_ed448_make_key(&rng, ED448_KEY_SIZE, &key) != 0) {
            fprintf(stderr, "Error: Ed448 key generation failed.\n");
            break;
        }

        int privDerLen = wc_Ed448PrivateKeyToDer(&key, privDer, static_cast<word32>(sizeof(privDer)));
        if (privDerLen <= 0) {
            fprintf(stderr, "Error: wc_Ed448PrivateKeyToDer failed (%d).\n", privDerLen);
            break;
        }

        if (wc_RNG_GenerateBlock(&rng, salt, static_cast<word32>(sizeof(salt))) != 0) {
            fprintf(stderr, "Error: salt generation failed.\n");
            break;
        }

        word32 encDerLen = static_cast<word32>(sizeof(encDer));
        int encRet = wc_EncryptPKCS8Key_ex(
            privDer, static_cast<word32>(privDerLen),
            encDer, &encDerLen,
            password.c_str(), static_cast<int>(password.size()),
            ENC_PKCS8_VER_PKCS5, ENC_PKCS8_PBES2, AES256CBCb,
            salt, static_cast<word32>(sizeof(salt)),
            kPkcs8Iterations, HMAC_SHA256_OID, &rng, nullptr);
        if (encRet <= 0) {
            fprintf(stderr, "Error: wc_EncryptPKCS8Key_ex failed (%d).\n", encRet);
            break;
        }
        encDerLen = static_cast<word32>(encRet);

        int encPemLen = wc_DerToPem(encDer, encDerLen, encPem, static_cast<word32>(sizeof(encPem)),
                                    PKCS8_ENC_PRIVATEKEY_TYPE);
        if (encPemLen <= 0) {
            fprintf(stderr, "Error: encrypted private key PEM encoding failed (%d).\n", encPemLen);
            break;
        }

        int pubDerLen = wc_Ed448PublicKeyToDer(&key, pubDer, static_cast<word32>(sizeof(pubDer)), 1);
        if (pubDerLen <= 0) {
            fprintf(stderr, "Error: wc_Ed448PublicKeyToDer failed (%d).\n", pubDerLen);
            break;
        }

        int pubPemLen = wc_DerToPem(pubDer, static_cast<word32>(pubDerLen),
                                    pubPem, static_cast<word32>(sizeof(pubPem)), PUBLICKEY_TYPE);
        if (pubPemLen <= 0) {
            fprintf(stderr, "Error: public key PEM encoding failed (%d).\n", pubPemLen);
            break;
        }

        if (!WriteFileBytes(outKey, encPem, static_cast<size_t>(encPemLen))) {
            fprintf(stderr, "Error: failed to write private key to '%s'.\n", outKey.c_str());
            break;
        }
        if (!WriteFileBytes(outPub, pubPem, static_cast<size_t>(pubPemLen))) {
            fprintf(stderr, "Error: failed to write public key to '%s'.\n", outPub.c_str());
            break;
        }

        printf("Generated encrypted Ed448 private key: %s\n", outKey.c_str());
        printf("Generated Ed448 public key:            %s\n", outPub.c_str());
        rc = 0;
    } while (false);

    wc_ed448_free(&key);
    wc_FreeRng(&rng);
    wc_ForceZero(privDer, sizeof(privDer));
    wc_ForceZero(encDer, sizeof(encDer));
    wc_ForceZero(encPem, sizeof(encPem));
    wc_ForceZero(salt, sizeof(salt));
    if (!password.empty()) wc_ForceZero(password.data(), static_cast<word32>(password.size()));
    return rc;
}

int CmdSign(int argc, char** argv) {
    std::string keyPath = GetArg(argc, argv, "--key");
    std::string passEnv = GetArg(argc, argv, "--pass-env");
    std::string inPath = GetArg(argc, argv, "--in");
    std::string outPath = GetArg(argc, argv, "--out");
    if (keyPath.empty() || inPath.empty() || outPath.empty()) {
        PrintUsage();
        return 2;
    }

    std::string password;
    const char* passPtr = nullptr;
    if (!passEnv.empty()) {
        if (!ReadEnvVar(passEnv, password)) {
            fprintf(stderr, "Error: environment variable '%s' is unset or empty.\n", passEnv.c_str());
            return 1;
        }
        passPtr = password.c_str();
    }

    std::vector<byte> keyPem, payload;
    if (!ReadFileBytes(keyPath, keyPem) || keyPem.empty()) {
        fprintf(stderr, "Error: failed to read private key '%s'.\n", keyPath.c_str());
        if (!password.empty()) wc_ForceZero(password.data(), static_cast<word32>(password.size()));
        return 1;
    }
    if (!ReadFileBytes(inPath, payload)) {
        fprintf(stderr, "Error: failed to read input file '%s'.\n", inPath.c_str());
        wc_ForceZero(keyPem.data(), static_cast<word32>(keyPem.size()));
        if (!password.empty()) wc_ForceZero(password.data(), static_cast<word32>(password.size()));
        return 1;
    }

    byte der[512]{};
    ed448_key key{};
    int rc = 1;

    do {
        int derLen = wc_KeyPemToDer(keyPem.data(), static_cast<int>(keyPem.size()),
                                    der, static_cast<int>(sizeof(der)), passPtr);
        if (derLen <= 0) {
            fprintf(stderr, "Error: failed to decode/decrypt private key PEM (%d). Check passphrase.\n", derLen);
            break;
        }

        if (wc_ed448_init(&key) != 0) {
            fprintf(stderr, "Error: wc_ed448_init failed.\n");
            break;
        }

        word32 idx = 0;
        int decRet = wc_Ed448PrivateKeyDecode(der, &idx, &key, static_cast<word32>(derLen));
        if (decRet != 0) {
            fprintf(stderr, "Error: wc_Ed448PrivateKeyDecode failed (%d). Is this an Ed448 key?\n", decRet);
            break;
        }

        if (!key.pubKeySet) {
            byte pub[ED448_PUB_KEY_SIZE]{};
            if (wc_ed448_make_public(&key, pub, sizeof(pub)) != 0) {
                fprintf(stderr, "Error: wc_ed448_make_public failed.\n");
                break;
            }
        }

        byte sig[ED448_SIG_SIZE]{};
        word32 sigLen = sizeof(sig);
        int signRet = wc_ed448_sign_msg(payload.data(), static_cast<word32>(payload.size()),
                                        sig, &sigLen, &key, nullptr, 0);
        if (signRet != 0 || sigLen != ED448_SIG_SIZE) {
            fprintf(stderr, "Error: wc_ed448_sign_msg failed (%d).\n", signRet);
            break;
        }

        if (!WriteFileBytes(outPath, sig, sigLen)) {
            fprintf(stderr, "Error: failed to write signature to '%s'.\n", outPath.c_str());
            break;
        }

        rc = 0;
    } while (false);

    wc_ed448_free(&key);
    wc_ForceZero(der, sizeof(der));
    if (!keyPem.empty()) wc_ForceZero(keyPem.data(), static_cast<word32>(keyPem.size()));
    if (!password.empty()) wc_ForceZero(password.data(), static_cast<word32>(password.size()));
    return rc;
}

int CmdVerify(int argc, char** argv) {
    std::string pubPath = GetArg(argc, argv, "--pub");
    std::string inPath = GetArg(argc, argv, "--in");
    std::string sigPath = GetArg(argc, argv, "--sig");
    if (pubPath.empty() || inPath.empty() || sigPath.empty()) {
        PrintUsage();
        return 2;
    }

    std::vector<byte> pubPem, payload, sig;
    if (!ReadFileBytes(pubPath, pubPem) || pubPem.empty()) {
        fprintf(stderr, "Error: failed to read public key '%s'.\n", pubPath.c_str());
        return 1;
    }
    if (!ReadFileBytes(inPath, payload)) {
        fprintf(stderr, "Error: failed to read input file '%s'.\n", inPath.c_str());
        return 1;
    }
    if (!ReadFileBytes(sigPath, sig) || sig.size() != ED448_SIG_SIZE) {
        fprintf(stderr, "Error: signature '%s' missing or not %d bytes.\n", sigPath.c_str(), ED448_SIG_SIZE);
        return 1;
    }

    byte der[256]{};
    int derLen = wc_PubKeyPemToDer(pubPem.data(), static_cast<int>(pubPem.size()),
                                   der, static_cast<int>(sizeof(der)));
    if (derLen <= 0) {
        fprintf(stderr, "Error: failed to decode public key PEM (%d).\n", derLen);
        return 1;
    }

    ed448_key key{};
    if (wc_ed448_init(&key) != 0) return 1;
    word32 idx = 0;
    int verified = 0;
    bool ok = wc_Ed448PublicKeyDecode(der, &idx, &key, static_cast<word32>(derLen)) == 0 &&
              wc_ed448_verify_msg(sig.data(), static_cast<word32>(sig.size()),
                                   payload.data(), static_cast<word32>(payload.size()),
                                   &verified, &key, nullptr, 0) == 0 &&
              verified == 1;
    wc_ed448_free(&key);
    if (!ok) {
        fprintf(stderr, "Ed448 signature verification FAILED.\n");
        return 1;
    }
    printf("Ed448 signature verification OK.\n");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        PrintUsage();
        return 2;
    }
    if (wolfCrypt_Init() != 0) {
        fprintf(stderr, "Error: wolfCrypt_Init failed.\n");
        return 1;
    }
    int rc = 2;
    if (strcmp(argv[1], "keygen") == 0) rc = CmdKeygen(argc, argv);
    else if (strcmp(argv[1], "sign") == 0) rc = CmdSign(argc, argv);
    else if (strcmp(argv[1], "verify") == 0) rc = CmdVerify(argc, argv);
    else PrintUsage();
    wolfCrypt_Cleanup();
    return rc;
}
