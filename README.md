# CPDM — 跨平台下载管理器

CPDM 是一个以 C++20 实现的跨平台下载引擎与桌面客户端，提供 C ABI、CLI、JSON-RPC、Qt 6 GUI
和浏览器扩展。实现遵循 [docs/high-level-design.md](docs/high-level-design.md) 与
[docs/architecture-design.md](docs/architecture-design.md)。

## 功能

- **HTTP/HTTPS**：HTTP/1.1、HTTP/2（由 libcurl 协商）、Range 探测、多分片下载
- **FTP/FTPS**：单流下载、`SIZE`/`MDTM` 探测、`REST` 断点续传
- **SFTP/SCP**：通过 libcurl 的 SSH 后端（libssh2）下载，支持 `RESUME_FROM` 续传
- **BitTorrent**：解析单文件/多文件 `.torrent`，HTTP(S) tracker，TCP peer wire，
  按块请求与 SHA-1 分片校验，分片位图持久化与断点恢复
- 暂停 / 恢复 / 取消 / 删除；默认保留 `.part`
- 优先级队列、全局/主机请求配额、全局/任务级令牌桶限速
- SQLite WAL、检查点提交、进程重启后的会话恢复
- 失败分类、指数退避、`Retry-After`、资源变化时保守重启
- SHA-256 完整性校验与原子发布（多文件种子按目录发布）
- JSON-RPC 2.0 over HTTP（Bearer 认证）与 CLI
- Qt 6 桌面 GUI（只消费 JSON-RPC 快照，不直接访问 SQLite）
- Chrome/Edge（MV3）与 Firefox 扩展，经 native messaging 调用本地守护进程
- 公共 C ABI（`include/cpdm/cpdm.h`）
- 单元测试 + 本地 HTTP/FTP/BitTorrent tracker/peer 集成测试

### BitTorrent 范围

当前实现是完整可用的下载客户端子集：

- 支持 `.torrent`（单文件、多文件）与 HTTP/HTTPS tracker
- 支持 TCP peer、bitfield/have、块请求流水线、分片 SHA-1 校验、断点续传
- **暂不支持** magnet 链接、DHT/PEX、UDP tracker 和做种上传
- 选择顺序为顺序填充；单个 peer 失败后自动切换其他 peer

### SFTP 依赖

SFTP 由 libcurl 提供，libcurl 必须使用 libssh2 构建。CI 在 Windows 使用
`vcpkg install "curl[ssh]:x64-windows-static-md"`，Linux 发行版与 Homebrew 的 libcurl
通常已包含 SSH 支持。若底层 libcurl 不含 SSH，任务会明确失败而不是静默降级。

## 目录结构

```text
include/cpdm/            公共 C ABI 与版本头
src/engine/              引擎 Reactor、任务状态机、调度、BitTorrent 事件接入
src/segment/             HTTP 分片规划
src/transport/http/      HTTP 元数据与 Range 校验
src/transport/bittorrent/ bencode、torrent 元数据、tracker、peer wire、存储、会话
src/storage/             定位写入、fsync、原子发布、I/O 线程
src/persistence/         SQLite 迁移与仓储
src/bandwidth/           全局 / 任务令牌桶
src/retry/               HTTP / libcurl 错误分类
src/rpc/                 JSON-RPC 分发、HTTP 服务端与客户端
src/common/              日志、URI、SHA-1/SHA-256、socket、native messaging
src/api/                 导出 C ABI 的共享库
apps/cli/                cpdm 命令行
apps/desktop/            Qt 6 桌面 GUI
apps/native-host/        浏览器扩展 native messaging host
extensions/browser/      Chrome/Edge 与 Firefox 扩展
tests/                   unit / integration
```

## 关键实现说明

- **串行状态转换**：任务状态变更在唯一 Reactor 线程执行。外部 API 通过有界命令队列提交并等待；
  libcurl 回调也在该线程运行。BitTorrent 会话拥有独立线程，通过事件队列回传进度/检查点。
- **磁盘与检查点顺序**：单个 I/O 线程按 FIFO 执行预分配、定位写、`fsync`、校验和发布，
  保证“数据落盘 → 同步 → SQLite 提交检查点”。缓冲区达到预算时用
  `CURL_WRITEFUNC_PAUSE` 对网络施加背压。
- **恢复**：HTTP 分片从 `durable_next` 继续；没有强 ETag/Last-Modified 时保守重启。
  FTP/SFTP 按 `REST`/`RESUME_FROM` 从已提交偏移继续。BitTorrent 以已校验分片位图恢复。
- **资源变化**：HTTP Range 返回 `200`、`Content-Range` 不匹配或验证器变化时销毁旧代次并重来。
- **发布**：HTTP/FTP/SFTP 使用同目录重命名；多文件种子在完整校验后重命名 `.part` 目录。
- **GUI**：每 1 秒轮询 `cpdm.list` / `cpdm.getGlobalStats`，所有操作都走 JSON-RPC。
- **扩展**：不自行开放控制端口；native host 仅把带令牌的请求转发到 loopback 守护进程。

## 构建

要求 CMake ≥ 3.24、C++20 编译器、libcurl 开发包。GUI 需要 Qt 6（Widgets、Network）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCPDM_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

平台示例：

```bash
# Ubuntu
sudo apt install libcurl4-openssl-dev ninja-build
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo

# macOS
brew install curl ninja
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH="$(brew --prefix curl)"

# Windows (PowerShell, vcpkg, 含 SFTP)
vcpkg install "curl[ssh]:x64-windows-static-md"
cmake -S . -B build -A x64 `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_INSTALLATION_ROOT\scripts\buildsystems\vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows-static-md
cmake --build build --config RelWithDebInfo
```

桌面 GUI：

```bash
sudo apt install qt6-base-dev qt6-base-dev-tools     # Ubuntu
cmake -S . -B build-gui -G Ninja -DCPDM_BUILD_GUI=ON -DCPDM_BUILD_TESTS=OFF
cmake --build build-gui --target cpdm-desktop
./build-gui/cpdm-desktop --url http://127.0.0.1:6800/jsonrpc --token TOKEN
```

Sanitizer 构建：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCPDM_ENABLE_SANITIZERS=ON
```

GitHub Actions 在 Linux GCC/Clang、macOS、Windows MSVC、ASan/UBSan 以及 Qt GUI 上构建测试，
见 [.github/workflows/ci.yml](.github/workflows/ci.yml)。

## 使用

```bash
# HTTP / FTP / SFTP
cpdm add https://example.com/file.zip --output ./downloads --segments 4
cpdm add ftp://user:pass@example.com/file.iso --output ./downloads
cpdm add sftp://user:pass@example.com/file.iso --output ./downloads

# BitTorrent
cpdm add --torrent ./ubuntu.torrent --output ./downloads

# 守护进程
cpdm daemon --data-dir ./cpdm-data

# 通过 RPC
cpdm add https://example.com/file.zip --rpc --token TOKEN
cpdm add --torrent ./file.torrent --rpc --token TOKEN
cpdm list --token TOKEN
cpdm status 1 --token TOKEN
cpdm pause 1 --token TOKEN
cpdm resume 1 --token TOKEN
cpdm remove 1 --token TOKEN --delete

# 通用调用
cpdm rpc cpdm.getGlobalStats
```

JSON-RPC 示例：

```json
{"jsonrpc":"2.0","id":1,"method":"cpdm.add","params":{"url":"https://example.com/file.zip","options":{"maxSegments":8}}}
```

```json
{"jsonrpc":"2.0","id":1,"method":"cpdm.add","params":{"torrentPath":"C:\\Downloads\\ubuntu.torrent","options":{"outputDir":"D:\\Downloads"}}}
```

## 桌面 GUI

`apps/desktop` 提供任务表（状态、大小、进度、速度、ETA、优先级）、任务详情、添加对话框
（URL 或 `.torrent`、输出目录、分片数、限速、优先级、覆盖）和设置对话框
（RPC 地址、令牌、全局限速、刷新间隔）。GUI 只读取快照并通过 RPC 发送命令。

## 浏览器扩展

`extensions/browser` 包含 Chrome/Edge MV3 与 Firefox 扩展、native messaging host 安装脚本。
安装步骤与安全说明见 [extensions/browser/README.md](extensions/browser/README.md)。

## C ABI

```c
#include <cpdm/cpdm.h>

cpdm_engine *engine = NULL;
cpdm_create(&engine);

cpdm_task_spec spec = {0};
spec.struct_size = sizeof(spec);
spec.url = "https://example.com/file.zip";
spec.max_segments = 8;
cpdm_task_id id = 0;
cpdm_add(engine, &spec, &id);

/* BitTorrent: */
cpdm_add_torrent(engine, "C:\\Downloads\\file.torrent", NULL, &id);

char *json = NULL;
cpdm_get_snapshot_json(engine, id, &json);
cpdm_free_string(json);
cpdm_destroy(engine);
```

## 测试覆盖

- 状态机、分片规划、令牌桶、重试分类、URI、SHA-1/SHA-256
- bencode、torrent 元数据、info-hash、路径穿越拒绝
- HTTP 多分片、暂停恢复、重启恢复、无 Range、未知长度、空资源、HTTP 错误
- FTP 下载与 `REST` 断点续传；SFTP 路由/失败路径
- BitTorrent 单文件与多文件：本地 tracker + peer，端到端校验
- JSON-RPC 鉴权、提交、查询、列表、删除；native messaging 帧
- C ABI 生命周期

## 设计文档

- [系统概要设计](docs/high-level-design.md)
- [系统架构设计](docs/architecture-design.md)

## 许可证

MIT，见 [LICENSE](LICENSE)。
