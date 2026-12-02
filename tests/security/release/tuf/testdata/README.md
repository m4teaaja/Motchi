# Strict Ed25519 fixture and comparison notes

This test-only corpus qualifies the strict Ed25519 admission checks in release/policy/tuf. It does not qualify a native TUF provider or the Windows provisioning helper. The checked-in file is ed25519-admission.txt, 955 rows, SHA-256 497283a3180b93273d0ee39e8b32bd7de49f3372e677d5df1eb0498879b2651e. The test fails closed if the digest or row count changes.

## Fixture provenance

- 768 rows are from the pinned Go upstream filippo.io/mostly-harmless/ed25519vectors module at v0.0.0-20210322192420-30a2d7243a94. Its source JSON SHA-256 is ed3dd0730ec5ef2dbfd629186fbefeb6299cbbf9a6ed94af0478f07291acacca and module sum is h1:oHn3iEYQCHVcHLEqtzCSizBZcnOSFk61oo8tKsbNrqI=. The included ED25519VECTORS-LICENSE.txt is the upstream BSD-style license (SHA-256 ccb6e433d42937be62bc7e8a7e7c636d8e74dd64870375ef0895f978feff6aa6).
- One row is RFC 8032's empty-message positive vector.
- Ten rows are a deterministic Go-generated valid vector plus signature/message shape mutations.
- 176 rows are synthetic signatures for 16 disposable TUF role graphs. They contain public keys, signatures and messages only; no private key material is checked in.

The production Go verifier depends on filippo.io/edwards25519 v1.2.0, pinned in go.mod/go.sum (h1:crnVqOiS4jqYleHd9vaKZ+HKtHfllngJIiOpNpoJsjo=). Its upstream Go Authors license is BSD-style (license file SHA-256 2d36597f7117c38b006835ae7f537487207d8ec407aa9d9980794b2030cbc067). libsodium 1.0.22 is selected for native Ed25519 primitive-provider qualification; this checkpoint uses it only in the test comparator, with no shipping dependency or cutover. The test-only comparator uses libsodium 1.0.22; source archive SHA-256 adbdd8f16149e81ac6078a03aca6fc03b592b89ef7b5ed83841c086191be3349, static libsodium.lib SHA-256 44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9, and upstream ISC license SHA-256 508a76d186356c0dd807a670ef510964f8724557024796a2c426c6c0e19ab683. The CMake target pins the exact static library hash. libsodium is not a shipping or Go dependency.

## Reproduction

Check CMake, Ninja, MSVC and Windows SDK identities against build/toolchains/toolchain-lock.json. Use the libsodium 1.0.22 source archive with the recorded SHA-256 and a static library matching its pin. From the pinned developer shell, configure and build the test-only comparator:

~~~powershell
$sodiumRoot = '<extracted libsodium 1.0.22 root>'
$sodiumLibrary = '<path to pinned static libsodium.lib>'
cmake -S tests/security/release/tuf/native_signatures -B out/native-signatures -G Ninja -DCMAKE_BUILD_TYPE=Release "-DMOTCHI_SODIUM_INCLUDE=$sodiumRoot/src/libsodium/include" "-DMOTCHI_SODIUM_LIBRARY=$sodiumLibrary" -DMOTCHI_SODIUM_LIB_SHA256=44de7c91780f6a97d362879bf02b72d5b17c76979f45d58ba5168bd89fca65a9
cmake --build out/native-signatures --config Release
~~~

Run the 955-row Go/native primitive comparison with the pinned Go 1.27.4 executable:

~~~powershell
$env:GOWORK = 'off'
$env:GOFLAGS = '-mod=readonly'
$env:MOTCHI_STRICT_ED25519_TEST_EXE = (Resolve-Path 'out\native-signatures\strict_ed25519_comparison.exe').Path
& '<absolute path to pinned Go 1.27.4>\bin\go.exe' test -count=1 -run '^TestStrictEd25519Comparison$' -v ./tests/security/release/tuf
~~~

The native binary must be the test comparator, never the shipping provisioner or a downloaded runtime. The recorded comparison executable SHA-256 is 1099f7ca2bd27ff3a54d63cdaf765319de1d68e75fa039ba319290f40718bd21; its PE hardening check passed for ASLR, high-entropy ASLR, DEP, CFG, CET and static CRT. It is an ignored local build output, not a checked-in artifact.

The separate 27-case TUF corpus is currently a Go-reference oracle run only:

~~~powershell
Remove-Item Env:MOTCHI_NATIVE_VERIFIER_TEST_EXE -ErrorAction SilentlyContinue
& '<absolute path to pinned Go 1.27.4>\bin\go.exe' test -count=1 -run '^TestNativeVerifierParityCorpus$' -v ./tests/security/release/tuf
~~~

It covers canonical JSON re-encoding, sequential root rotation, thresholds, exact target identity, expiry, rollback, assignment applicability and malformed input. Native TUF differential execution is NOT_RUN because no qualifying native TUF implementation is selected. These local checks are not Q01/Q12 evidence for a release artifact.
