---
name: release-signing-setup
description: "Where Vishwakarma's code-signing and Ed448 manifest-signing keys live, how wolfSSL/ManifestSignTool signs releases, and how GenerateRelease.ps1 packages Jantar/Mantar"
metadata:
  node_type: memory
  type: project
  originSessionId: 3d9949f0-e8e5-4042-b282-964b2b5d55c4
  modified: 2026-12-23T01:03:00.000Z
---

Release signing for Mission Vishwakarma (migrated to **wolfSSL + Ed448 + RSA-4096** in commit `014dd1d`, Dec 2026; v2 Jantar/Mantar frozen-launcher pipeline finalized in `45061cf`):

- **No private keys in git:** Only public certificates/keys are tracked (`code-miscellaneous/RootCA-MV-02.crt`, `code-miscellaneous/MV-CodeSigner-02.crt`, `code-miscellaneous/ManifestSigner-02.pub`). `.gitignore` excludes `*.pfx` and `*.key`; all legacy `-01` keys were rotated and purged from git history.
- **Ed448 manifest signing (`ManifestSigner-02`):** Uses native `code-core/ManifestSignTool.exe` (statically linked against **wolfSSL/wolfCrypt**, PBKDF2-HMAC-SHA256 600k iterations for encrypted PKCS#8 PEM). Produces 114-byte raw RFC 8032 Ed448 `.sig` files over `*_release_details.json`. The public key (`ManifestSigner-02.pub`) is hardcoded in `code-core/SoftwareUpdate.cpp`.
- **CI secrets (`nightly.yml`):** `MANIFEST_SIGN_KEY_B64` (base64 encrypted Ed448 private key PEM) and `MANIFEST_SIGN_PASSWORD`. Never store secrets or passwords in the repo. `BetaTest` (CI) builds are Ed448-signed only (no CA Authenticode).
- **Authenticode signing (`Stable` builds):** RSA-4096 cert (`MV-CodeSigner-02.crt` chaining to `RootCA-MV-02.crt`, or commercial CA cert via `-CertThumbprint` / `-PfxPath`). Used locally for Tuesday `Stable` releases and quarterly offline installers / rare launcher rebuilds.
- **Pipeline (`code-miscellaneous/GenerateRelease.ps1`):** v2 Chrome-style frozen launcher + flat version folders (`YYYYMMDD.(Stable|BetaTest).<8hex>`) + `code-miscellaneous/launcher-release.json`. Builds and publishes `-App Jantar` or `-App Mantar` individually across `-Channel Stable` (`stable` release tag) and `-Channel BetaTest` (`nightly` release tag).
