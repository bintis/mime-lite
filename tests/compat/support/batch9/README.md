# Batch 9 external fixtures

These helpers are test-only. Use a disposable isolated guest C: drive. The normal compatibility runner still refuses to switch an already-running VM.

- `make-fonts.py OUTPUT` requires FontTools and generates a synthetic variable font, independently instantiated static references `variable-ref0.ttf` through `variable-ref4.ttf`, and an italic face `variable-italic.ttf`. Place `variable*.ttf` beside `batch9e-font-instance-{x64,x86}.exe`.
- `make-tdh-fixture.py OUTPUT` needs llvm-rc/lld-link and builds the two `tdh-fixture-ARCH.dll` resources beside `batch9f-tdh-ARCH.exe`. This test registers and removes a unique temporary provider and requires an elevated guest test process.
- `make-tls-fixtures.py OUTPUT` and `convert-tls-fixtures.py OUTPUT` use OpenSSL to generate only local test identities. Copy `client-root.der`, both `client-*.der`, and both `client-*.blob` beside the client-certificate probes. Keep `client-server.py OUTPUT` alive on ports 18543/18544 throughout testing. No real account keys or certificates are used. PFX files are generated for recording a known unsupported import path; current client tests use explicit CNG private-key blobs.
- `tls-server.py OUTPUT` serves the previous HTTP/TLS cases on ports 18443–18445. Its output directory must contain the separately generated `server.pem`, `server.key`, and `server.der` localhost certificate fixtures.
- `font-check.c` links against `guest/lib/ttf/*.c` as a host sanitizer test and prints metrics and outline hashes for 96 characters. Optional arguments select a named instance and a diagnostic character.
- `fuzz-var.c` links the same sources with `-fsanitize=fuzzer,address,undefined`. Set `MIME_TTF_FUZZ_FONT` to the generated variable.ttf. Mutation inputs start with a table selector 0=fvar, 1=avar, 2=gvar, 3=HVAR followed by raw table bytes.
- `batch9c-registry-backup` requires an elevated guest test process; it restores test token privileges and removes its disposable key.

Do not infer product correctness from compilation alone. Keep original failures, fixture versions, binary hashes, and exact source provenance with the run results.

- `check-cpu-topology.py SOURCE_ROOT OUTPUT_DIR` builds the production x64 CPUID decoder against synthetic Intel/AMD and overflow fixtures under host ASan/UBSan. It does not substitute for physical Intel/ARM testing.
- `check-theme-retention.c` links `guest/lib/msstyles/msstyles.c` under host sanitizers and compares an old and new theme: inherited properties, original class relationships, and image selection at 96/144/192/288 DPI.
- `batch9d-chrome` exercises the file dialog in a disposable profile and writes `batch9-filedlg-ARCH.bmp` in its guest temporary directory for visual inspection.
- Run `batch9c-internet-defaults-ARCH.exe seed` on the previous build in a disposable profile. Stop the VM, start the new build with that profile, and run both probes without `seed` to verify the previous settings survive.
