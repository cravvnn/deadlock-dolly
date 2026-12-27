### Deadlock Dolly v0.8.23-beta

**0.8.23-beta**

- **Support for Deadlock build 6913 (Dec 11 2026 hotfix).** *Before:* launching Replay or Stage mode after Deadlock's build 6913 update stopped with an unsupported game build message because `client.dll` and `engine2.dll` changed. *After:* Dolly updates its client and engine profiles, replay-stream and movie-audio tables, runtime contracts, gameplay-effects filter, particle table, Scene Builder light/shadow pins, and stock provenance for build 6913 (live-verified on build 6913 Stage Midtown) while preserving support for earlier reviewed builds.

- **Fix SSL certificate verification failures in Updater and Steam QR downloads (`CERTIFICATE_VERIFY_FAILED`).** *Before:* on Windows PCs whose local certificate store had not lazily cached newer Sectigo or Let's Encrypt root certificates, **Check for updates**, **Sign in with Steam QR** (pre-winter map DepotDownloader fetch), and other built-in HTTPS downloads failed with `unable to get local issuer certificate`. *After:* Dolly ships the Mozilla CA root bundle (`certifi`) alongside the Windows certificate store with `VERIFY_X509_TRUSTED_FIRST` across the updater, Steam QR helper fetch, build definitions, Source2Viewer, webcam face add-on, and Stage Collab connections so strict TLS verification succeeds reliably on clean Windows systems.
