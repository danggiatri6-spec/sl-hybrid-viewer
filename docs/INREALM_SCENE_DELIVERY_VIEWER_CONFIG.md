# InRealm Scene Delivery Deployment Configuration

The Viewer accepts the Scene Origin only from deployment-controlled configuration. It must never be copied from a scene manifest, catalog record, package publisher, or grant response.

## Controller settings

Populate these fields before calling `HybridWorldController::configureRuntimeApi()`:

- `settings().scene_origin_url`: the trusted HTTPS origin only, for example `https://scene-origin.example`. Do not include a path, query, fragment, username, or password.
- `settings().scene_cache_root`: an absolute local directory writable by the Viewer process. The downloader creates content-addressed package directories beneath it.
- `settings().api_base_url` is set by `configureRuntimeApi()`; the Scene Origin is a separate host and trust boundary.

When both Scene Delivery fields are non-empty, `configureRuntimeApi()` calls `configureSceneDelivery()` and rejects an invalid or partial configuration. When both are empty, Runtime API configuration remains usable without automatic package delivery.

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
