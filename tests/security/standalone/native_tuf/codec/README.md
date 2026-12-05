# Native standalone QA trust-state codec

This target is a test-only strict V1 decoder and canonical serializer for the persisted record and enrollment marker. It is intentionally not connected to the repository root build or any shipping target. It does not open state paths or implement locks, enrollment, transitions, or publication.

Configure offline with the verified local nlohmann/json 3.12.0 source:

```powershell
cmake -S tests/security/standalone/native_tuf/codec -B out/native-tuf-codec -G Ninja `
  -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="$PWD/out/deps/json" `
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build out/native-tuf-codec --config Release
out/native-tuf-codec/native_tuf_codec_test.exe
```

The executable checks the pinned fixture corpus and exact typed failures. `LoadState` takes marker bytes, record bytes, clock policy, requested environment and an authenticated root chain beginning at the initial root. It validates marker, record and relationships before anchor/environment/root binding. A successful load returns either normal operations or a `RotateRootOnly` variant carrying the exact immediate successor identity, so an earlier chain root cannot be used as an unrestricted state. The caller remains responsible for authenticating the supplied chain and enforcing the returned operation restriction.
