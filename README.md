# SKS-Lands

> SKS Lands — Shulker Studio Suite (SKS)

Shulker Studio Suite（SKS）领地插件：提供高性能空间索引、细粒度角色/环境旗标、领地信任、所有权过户与原生表单管理界面。

适用环境：**Windows x64 Server · LeviLamina `26.60.*`**

## 依赖

- 必需：`LeviLamina 26.60.*`、`SKS-Core ^0.2.0`
- 可选：`SKS-Ranks`（权限节点与配额联动）、`SKS-Teams`（队伍领地与联盟联动）

## 开发者接入

在下游插件的 `xmake.lua` 中引入纯头文件契约包 `sks-lands-api`（零 `.lib` 链接）：

```lua
add_repositories("shulker-repo https://github.com/Shulker-Studio/xmake-repo.git")
add_requires("sks-lands-api 0.1.0")
```

## 构建（Server）

```bash
xmake f -y -p windows -a x64 -m release --target_type=server
xmake
```

构建产物位于 `bin/` 目录。

## 许可证

本项目采用 [GNU Affero General Public License v3.0](LICENSE) 开源协议。
