# HybridWorld Avatar Descriptor and Appearance Bridge — v1

Status: implementation contract. This document defines the boundary between account identity, reusable appearance assets and transient runtime pose. It does not authorize copying or uploading Second Life cache data.

## 1. Three separate data planes

### Identity and presentation descriptor

`HybridWorldAvatarDescriptor` is a versioned, provider-neutral record:
- `schema_version`: descriptor schema version.
- `avatar_id`: stable InRealm runtime identity.
- `identity_provider` and `identity_subject`: provider-scoped opaque identity values.
- `display_name`: presentation label, not an authorization key.
- `appearance_assets[]`: immutable, opaque asset references with provider, version, content digest, media type and authorization scope.

The descriptor contains no position, rotation, animation frame or movement state.

### Transient runtime state

Avatar pose and motion remain in `AvatarWorldState` and the Runtime v1 `avatar.state` stream. They are ephemeral, sequence-checked and scoped to a live world session. They must not be written into the identity descriptor or treated as an appearance revision.

### Appearance bytes

Appearance references resolve separately through an authorization-aware asset provider. A hash proves byte identity only; it does not prove ownership, permission or license.

## 2. SL appearance bridge

- Do not upload SL inventory, wearable UUID lists, texture UUIDs, mesh UUIDs or raw viewer cache files by default.
- Local SL cache reuse is a local-only optimization until the resident has an explicit rights path and grants the requested scope.
- An authorized transfer must use a provider-issued opaque reference and a verifiable grant. A raw SL cache UUID or content hash is never a grant.
- Server-side persistence requires a separate ADR covering consent, rights, retention, revocation, deletion and cross-user visibility. This v1 contract does not authorize that persistence.

## 3. Remote avatar resolution and fallback

Resolution order:
1. Resolve the descriptor for the authenticated InRealm avatar identity.
2. Resolve each appearance asset only when its authorization scope is valid for the requesting world/session.
3. Validate schema version, content digest, media type and supported rig/material features.
4. If any required asset is missing, unsupported, expired or revoked, render the existing provider-neutral remote proxy with identity label and synchronized pose.
5. Never block presence or movement because a high-fidelity appearance asset cannot be resolved.

A revoked grant invalidates the resolved appearance cache entry; it does not invalidate the user's runtime identity or presence session.

## 4. Coordinate and compatibility invariants

- Descriptor and appearance references contain no SL region, parcel or global position.
- Runtime pose uses InRealm world-local coordinates.
- SL presentation coordinates are an optional local bridge and must not be required to resolve a remote avatar.
- SL-native appearance remains owned by SL; InRealm may display it only through a valid authorized path.

## 5. Acceptance tests

- Descriptor schema version and opaque provider references survive serialization.
- Runtime pose changes do not mutate the descriptor or appearance revision.
- Two clients in one InRealm instance receive the same descriptor identity and independent transient pose updates.
- Missing, unsupported and revoked appearance references all fall back to the remote proxy.
- A hash or cache identifier alone cannot authorize asset resolution.
