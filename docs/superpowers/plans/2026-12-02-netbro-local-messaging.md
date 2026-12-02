# NetBro Local Messaging Implementation Plan

> **For agentic workers:** execute inline using superpowers:executing-plans.

**Goal:** provide a usable permissions profile and prove local commands and
updates through real msgserv and appframework processes.

**Architecture:** existing publish/subscribe over AF_UNIX; a separately selected
NetBro profile shared by brouk and its PUNos snapshot. No new broker protocol.

**Tech Stack:** C11 freestanding PUNos ELF, Python 3 integration harness, GNU Make.

**Spec:** ../specs/2026-12-02-netbro-local-messaging-design.md

## Global Constraints

- Topics: netbro.commands and netbro.updates.
- Application publishes commands and subscribes to updates; client is inverse.
- Application IDs and generated secrets must agree with the input catalogue.
- Preserve existing unrelated permissions and empty default catalogues.
- Separate local branches; no push, PR, merge or remote writes.

## Review Focus

- Reverse publish or subscribe must fail without delivering an event.
- Duplicate deliveries, lost subscription after reconnect, wrong sender or payload.
- Missing/wrong secrets, malformed test commands and bounded cleanup on failure.
- Both source and integrated profile must pass the same behavioral test.
- Tests must not claim WebSocket or graphical application acceptance.

## Tasks

- [x] Establish baseline: existing PUNos host and system integration suites.
- [x] Add a native appframework peer and behavioral NetBro integration test.
- [x] Observe missing-profile failure before adding the permissions profile.
- [x] Add the profile, Make target and usage documentation to brouk.
- [x] Mirror profile/test/target in PUNos and include it in CI host verification.
- [x] Check commands, updates, reverse permissions, identities, large payload,
      reconnect, missing/wrong secrets and shutdown through the real broker.
- [x] Run the existing suites, inspect diffs, request an independent review,
      fix material findings and report any platform limitations.

## Execution record

- Source bases: brouk bbd12921e29530b33b71d8335452588a84838d69;
  PUNos 62236529450091b3c3c9a0b630e2a4e2f94990a1.
- Isolated local clones on codex/netbro-local-messaging in netbro-work/.
- Linux x86_64 tests use existing punos-build image in an isolated container.

- IDs netbro-app and netbro-client explicitly confirmed by user.
- Baseline native libraries/services/application layer and appframework integration passed.
- The acceptance test initially failed with a missing NetBro profile; after adding
  the profile, command/update and inverse-permission scenarios passed.
- Full standalone brouk make check passed on pinned PUNos 05408626; integrated
  msgserv make check and appframework check/check-system passed on 62236529.
- Independent review found CI did not invoke the aggregate check target and a
  startup cleanup leak in the new test harness. Both fixed and re-reviewed.
- Stalled startup reproduced with a real child process: both harness copies
  stop and reap it after a bounded timeout.
- Explicit opt-in profile avoids registering nonexistent production binaries.
- Final full suite completed with exit 0. Production initramfs built twice
  with identical SHA-256; smoke initramfs also built successfully.
- QEMU guest boot was not run; verification covers native Linux x86_64
  processes and image builds, not a running complete guest.

- Local brouk commit: 200c9c314278ac2926c9a6a30caa2fb37773d51f.
  PUNos snapshot upstream.json points to this exact local, unpublished revision.
