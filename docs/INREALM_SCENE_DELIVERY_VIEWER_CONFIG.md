# InRealm Scene Delivery Deployment Configuration

The Viewer accepts the Scene Origin only from deployment-controlled configuration. It must never be copied from a scene manifest, catalog record, package publisher, or grant response.

## Viewer startup settings

The Viewer reads the deployment-controlled `InRealmSceneOriginUrl` saved setting. It computes the cache root beneath its per-user `LL_PATH_CACHE` directory as `inrealm_scene_packages`, so no shared/system path or manually supplied cache path is needed.

The Viewer startup loop copies these values into the Controller before calling `HybridWorldController::configureRuntimeApi()`:

- `settings().scene_origin_url`: the trusted HTTPS origin only, for example `https://scene-origin.example`. Do not include a path, query, fragment, username, or password.
- `settings().api_base_url` is set by `configureRuntimeApi()`; the Scene Origin is a separate host and trust boundary.

When `InRealmSceneOriginUrl` is non-empty, the Viewer configures Scene Delivery using the trusted origin and its per-user cache directory. When it is empty, Runtime API configuration remains usable without automatic package delivery. The startup loop also detects changes to the API origin or Scene Origin and reapplies configuration.

## Entry flow

After a successful Runtime enter or resume response, the Controller:

1. Establishes the Runtime session and realtime channel.
2. Requests the authoritative entity snapshot.
3. Requests a short-lived package download grant through the authenticated InRealm API.
4. Passes only the returned Scene Origin grant to the trusted Scene Origin downloader.
5. Verifies the manifest digest and every downloaded file digest before cache finalization.
6. Loads the verified package manifest through the existing Viewer scene loader.
7. Requests the authoritative entity snapshot again because loading the base package replaces transient entity state.

The InRealm access token is sent only to the InRealm Runtime API. It is never sent to the Scene Origin.

## Cache and privacy

The cache root is local to the Viewer installation/user profile and must not be shared across operating-system users unless filesystem permissions deliberately enforce isolation. Do not put credentials, grant tokens, or private asset URLs in the cache path. Scene grants are short-lived and are not persisted.

## Current integration boundary

This flow loads the scene package's base GLB and its package resources. Runtime `gltf_instance` entity `asset_uri` values still require a separate authenticated asset-resolution/cache path; do not assume they are implicitly covered by the base scene package grant.

## SL parcel anchor policy

An SL parcel is an optional connection and identity anchor, not a fixed-size InRealm land unit. The Viewer must not require a 4m × 4m parcel, synthesize a 4m × 4m fallback parcel, or reject an otherwise valid InRealm entry because the SL parcel has a different footprint. The current Viewer startup path still requires a valid SL region and current parcel context to capture the connection anchor; it no longer requires a 4m × 4m parcel or parcel-center positioning. A truly parcel-free / SL-independent standalone entry path is a separate follow-up and must not be treated as implemented by this integration.
