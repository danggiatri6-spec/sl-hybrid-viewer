# HybridWorld Content-Addressed Asset Cache

## Decision

HybridWorld/UVW-owned assets use a persistent, content-addressed disk cache, isolated from the Second Life Viewer cache. Room changes and scene unloads never clear this cache. SL-native assets remain exclusively under SL Viewer cache and native permission/rendering rules.

The physical object identity is the lowercase SHA-256 of the exact stored bytes. Room manifests map logical asset IDs to hashes. CDN URLs, room IDs, filenames and signed URL parameters are never cache keys. The same tree, chair, texture or audio file referenced by many rooms is stored once.

## Asset coverage

- glTF/GLB room shells, furniture, props and vegetation
- KTX2 textures
- R32 terrain payloads, with typed metadata for dimensions, encoding, endianness, scale/offset, bounds and version
- Room music/audio, only where the asset policy explicitly permits local/offline caching

A GLB with embedded resources is one content object. A glTF with external buffers/images must list each dependency as a separate hash-addressed object. This enables cross-room deduplication.

## Authenticated manifest

Each manifest entry contains SHA-256, exact byte length, media type/format version, decoder metadata, dependency hashes and authorization/cache policy (including offline rights and optional expiry/revocation). Authenticate the manifest through the service before trusting it. Content hashes prove byte identity/integrity, not ownership or permission.

Never trust manifest-supplied filesystem paths. Construct paths only from validated 64-character lowercase hex digests:
`hybridworld_cache/sha256/<first-two-hex>/<full-hash>.<safe-extension>`.
The extension is only a decoder hint, never identity.

## Read/write lifecycle

1. Fetch and authenticate the room manifest.
2. Validate digest syntax, declared size, media type and cache authorization.
3. If the hash file exists, verify it on first use per process and after unclean shutdown. A verified entry can be reused immediately; update last-access metadata.
4. If absent/corrupt, stream to a unique temporary file on the same filesystem, enforce declared/configured size limits, and compute SHA-256 while writing.
5. Require exact byte count and digest match. Flush/close, then atomically rename to the final content-addressed path. A partial file is never visible as a cache hit.
6. Concurrent requests for one hash share a single in-flight download. If another writer wins, verify/reuse the winner and discard the temporary file.
7. Only verified and authorized content reaches a decoder. Mismatches, truncation, unsupported formats and unauthorized entries fail closed.

A new room revision points to new hashes. Old versions remain cached until LRU eviction or explicit user clearing. Unchanged hashes never require downloading the asset body again.

## Disk budget and LRU

- Initial default: 10 GiB; user configurable (suggested range 5–50 GiB) with usage display and explicit clear action.
- Track size, last successful access, last verification, media type, active-use leases and optional user/offline pins.
- Evict least-recently-used entries only when over budget; trim toward 90% of budget to avoid repeated churn.
- Never evict active decoder/renderer leases, in-flight downloads or explicitly pinned assets.
- Scene unload releases runtime leases; it does not delete cached files.
- Maintain a minimum free-disk reserve in addition to the cache budget. If no safe eviction candidate exists, stop cache insertion and report quota pressure.
- Cache files are authoritative; if the index is missing/corrupt, rebuild by scanning hash-named files and verify lazily. Persist metadata/index updates atomically.
- “Permanent” means survives app restarts and room changes until size-policy eviction or user clearing, not unlimited disk growth.

## Security and lifecycle

- Cache only HybridWorld/UVW assets authorized for this client/user. Never import SL cache files or extract SL runtime assets.
- Authorization is separate from cache presence. Protected/expiring assets must re-check policy on each room entry when required; a cache hit must not bypass revocation or offline-rights rules.
- Validate decoder limits and metadata before parsing untrusted GLB/glTF, KTX2, R32 and audio.
- Prevent path traversal, symlink/reparse-point escapes and unsafe extensions. Do not log signed CDN URLs or private manifest tokens.
- Crash recovery removes abandoned temp files only after confirming no active writer owns them. Writes use same-volume atomic rename and serialized/transactional metadata updates.

## API boundaries

Keep storage independent from network and rendering:
- `IHybridWorldAssetSource`: authenticated manifest lookup and byte streaming by hash.
- `HybridWorldAssetCache`: lookup, digest verification, atomic insertion, leases, LRU and quota.
- `HybridWorldAssetResolver`: resolve room logical IDs/dependency graphs into verified local objects.
- Decoder/renderer: consumes only verified assets and holds leases while resources are live.

The cache must not know SL object IDs, SL inventory, SL permissions or SL cache paths.

## Implementation sequence

1. Implement a standalone storage module with injectable digest/filesystem seams; no HTTP dependency in the storage layer.
2. Add deterministic tests: hash mismatch, truncation, same-hash concurrent requests, crash/temp cleanup, index rebuild, LRU order, quota pressure, active leases and pins.
3. Add authenticated manifest/source adapter and single-flight downloader.
4. Route GLB/glTF and external dependencies through the resolver.
5. Add KTX2, R32 terrain and room-audio typed metadata/decoder limits.
6. Add cache directory/budget/usage/clear settings. Clearing must defer deletion of active leases.
7. Add metrics: hits/misses, CDN bytes avoided, verification failures, evictions, load latency and quota pressure.

## Acceptance criteria

- Re-entering a room with unchanged hashes downloads no asset bodies.
- Two rooms sharing a hash store one physical object.
- Changed content produces a new object without overwriting the old one.
- Corrupt, truncated, mismatched or unauthorized bytes never reach a decoder.
- Room changes/unloads never clear the persistent cache.
- LRU respects budget, free-space reserve, active leases and pins.
- SL cache paths and contents are untouched.


## Current code status (Phase 1)

The Viewer now contains a standalone `HybridWorldAssetCache` storage primitive registered in `indra/newview/CMakeLists.txt`. It provides hash-key validation, stream size limits, temporary-file writes, injected SHA-256 verification before atomic installation, RAII active-use leases, per-process verified-hit metadata, filesystem-timestamp LRU ordering, configurable budget enforcement, usage reporting and clear-unused behavior.

The cache module deliberately requires an injected vetted SHA-256 file provider and fails initialization without one. This repository branch has not yet wired a production crypto provider or instantiated the cache from the HybridWorld controller. The current implementation also does not yet provide network/manifest integration, cross-process single-flight, crash-temp scavenging, fsync-level durability, persistent pins, decoder integration, settings UI or automated tests. Those are follow-on tasks, not completed functionality.
