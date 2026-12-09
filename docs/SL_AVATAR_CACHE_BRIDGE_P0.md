# SL Avatar Cache Bridge — Viewer P0

This folder-level implementation starts the device-local appearance bridge.

## Implemented in P0 foundation

- Capture a snapshot from the currently logged-in user's own SL avatar.
- Record only currently worn wearable asset references and available baked texture references.
- Mark the snapshot as `device_private_only`.
- Do not include inventory item IDs, inventory names, credentials, cookies, capability URLs, cache paths, or session IDs.
- Do not upload the snapshot or its identifiers to InRealm.
- Do not modify or delete the original SL cache.

The source asset and baked texture UUIDs are retained solely as local lookup keys for the next cache-reader step. This is not a transfer of SL inventory objects or products.

## Not implemented yet

- Reading the referenced bytes from the SL asset/texture cache.
- Hashing and atomically copying eligible bytes into the private InRealm cache.
- Decoding/transcoding resources for the InRealm renderer.
- Hair/attachment object dependency capture and attachment transforms.
- Avatar rendering outside the SL avatar pipeline.
- Shared-cache distribution or Avatar Presence.

## Next P0 steps

1. Resolve each captured reference against the existing local cache without initiating a network fetch.
2. Verify file completeness, media type, size limits, and SHA-256.
3. Copy eligible bytes into a versioned private InRealm cache using staged writes and atomic promotion.
4. Build an appearance manifest with explicit missing/unsupported diagnostics.
5. Integrate the manifest with the local InRealm avatar renderer.
