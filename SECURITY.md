# Security Policy

## Reporting a Vulnerability

If you discover a security vulnerability in Mission Vishwakarma (`Jantar`, `Mantar`, the extension worker, the updater/installer, the telemetry/newsletter server, or the website), please **do not** open a public GitHub issue.

Instead, report it privately by email to:

- **Email:** `mv@ramshanker.in`

Please include as much detail as possible (affected component/version, reproduction steps, or proof-of-concept file) so we can reproduce and address the issue promptly.

## Pre-Alpha Security Posture & Hardening Roadmap

Mission Vishwakarma is currently in early pre-alpha development. Please **do not open untrusted `.dxf`, `.std`, or `.bha` files** until OS-level sandboxing (`AppContainer` + Job Object) and parser fuzzing are completed.

For full details on our threat model, current defenses, and prioritized security hardening roadmap, see:
- [website/content/software/security.md](website/content/software/security.md) ([online documentation](https://mv.ramshanker.in/software/security/))
