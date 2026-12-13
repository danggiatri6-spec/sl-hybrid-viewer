# SL Hybrid Viewer — InRealm 模式使用说明

## 1. 模式切换快捷键与菜单
- **快捷键**：`Ctrl + Shift + F9`（在 InRealm 地块模式与 Standard SL 标准模式之间切换）。
- **菜单入口**：顶部菜单 **`World`（世界） → `Toggle InRealm Mode`**。
- 手动暂停/恢复时，已加载的地形与水体网格会保留，可随时按 `Ctrl + Shift + F9` 快速切回。
- 瞬移离开绑定地块时，自动退回 `StandardSecondLife` 标准模式。

## 2. Debug Settings 初始配置（无需重启 Viewer）
在 Viewer 中按 **`Ctrl + Alt + Shift + S`** 打开 **Debug Settings**，搜索并配置以下两项：

| 配置项 | 说明 | 示例 |
| :--- | :--- | :--- |
| `InRealmCloudApiBase` | InRealm2 后端 API 基础地址 | 本地开发：`http://127.0.0.1:8000`；生产环境：`https://api.yourdomain.com` |
| `InRealmGatewayToken` | 对应 Region 的 Gateway Token（`X-InRealm-Gateway`） | 由后台 `POST /api/v1/gateways` 生成的 `gtk_...` |

> 配置修改后，直接按一次 `Ctrl + Shift + F9` 会实时读取新配置并重新拉取当前地块场景。

## 3. 聊天调整场景高度（Viewer 内置拦截）
在 Viewer 本地聊天栏直接输入以下命令即可实时调整当前地块的 `anchor_z`。**Viewer 会在本地拦截，不会广播到 SL 公共聊天，也不会刷屏给周围玩家。**

### 支持的命令格式
- **前缀**：`/inrealm ...`（频道 0）或 `/88 ...`（频道 88）
- **相对升高**：`/inrealm up 1.5`、`/inrealm 升高 1.5`、`/88 up 2`、`/88 +1.5`
- **相对降低**：`/inrealm down 1`、`/inrealm 降低 1`、`/88 down 0.5`、`/88 -1`
- **设置绝对高度**：`/inrealm z 52`、`/inrealm height 49.5`、`/inrealm 高度 52`、`/88 set 50`

> 高度值会自动钳制在 `-50.0 ~ 4096.0` 米范围内。执行成功后，Viewer 会弹出 `SystemMessageTip` 提示并**立即重新拉取刷新地形与水体高度**。

## 4. 后端接口与权限控制
聊天调高功能调用后端接口 **`POST /api/v1/sl/anchor-command`**：

- **请求头**：`X-InRealm-Gateway: <gtk_...>`
- **请求体示例**：
  ```json
  {
    "region_name": "Halosaur",
    "region_corner": "<...>",
    "speaker_uuid": "<SL Avatar UUID>",
    "message": "up 1.5"
  }
  ```
- **发言者权限**：通过后端环境变量 `INREALM_EDITOR_AVATAR_UUIDS` 配置逗号分隔的允许修改高度的 SL Avatar UUID 白名单。未在白名单内的发言者将返回 `403`（未配置白名单时仅校验 Gateway Token）。
- **部署注意**：
  - 本地联调时需确保 `127.0.0.1:8000` 运行的是包含 `POST /api/v1/sl/anchor-command` 的 `inrealm2-cloud` 版本；
  - 正式上线后将 `InRealmCloudApiBase` 切换为公网 HTTPS 地址即可。

## 5. 备用方式：SL 场景内 LSL 脚本监听
针对未安装 SL Hybrid Viewer、仅使用官方 Viewer / Firestorm 的管理人员，可在地块内放置方块并放入 LSL 脚本，监听频道 `88` 后通过 `llHTTPRequest` 转发至同一公网 HTTPS 接口 `POST https://api.yourdomain.com/api/v1/sl/anchor-command`（SL 服务器无法访问 `127.0.0.1`）。
