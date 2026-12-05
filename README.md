# CPDM — 跨平台下载管理器

CPDM 是一个以 C++20 实现、通过 C ABI / CLI / JSON-RPC 对外提供能力的跨平台下载引擎。本仓库按
[docs/high-level-design.md](docs/high-level-design.md) 与
[docs/architecture-design.md](docs/architecture-design.md) 的模块划分实现首个可运行里程碑：

- HTTP/1.1、HTTP/2（由 libcurl 协商）、HTTPS
- Range 探测与多分片下载、动态并发请求配额、按主机限流
- 暂停 / 恢复 / 取消 / 删除，默认保留 `.part` 临时文件
- SQLite WAL 持久化、检查点提交、进程重启后的会话恢复
- 全局 / 任务级令牌桶限速
- 失败分类、指数退避、`Retry-After`、资源变化时保守重启
- SHA-256 完整性校验与同目录原子发布
- JSON-RPC 2.0（HTTP POST，Bearer 认证）与命令行客户端
- 公共 C ABI（`include/cpdm/cpdm.h`）
- 本地可控 HTTP 测试服务 + 单元 / 集成测试

尚未包含（按设计文档属于后续里程碑）：Qt 桌面 GUI、浏览器扩展、FTP/SFTP/BitTorrent。

## 目录结构

```text
include/cpdm/            公共 C ABI 与版本头
src/engine/              引擎 Reactor、任务状态机、调度
src/segment/             分片规划
src/transport/http/      HTTP 响应元数据与 Range 校验
src/storage/             定位写入、fsync、原子发布、I/O 线程
src/persistence/         SQLite 迁移与仓储
src/bandwidth/           全局 / 任务令牌桶
src/retry/               HTTP / libcurl 错误分类
src/rpc/                 JSON-RPC 分发、HTTP 服务端与客户端
src/common/              日志、URI、SHA-256、socket
src/api/                 导出 C ABI 的共享库
apps/cli/                cpdm 命令行
tests/                   unit / integration
```

## 关键实现说明

- **串行状态转换**：所有任务状态变更都在唯一的引擎 Reactor 线程执行。外部 API 通过有界命令队列
  提交请求并等待结果；libcurl 回调也在该线程运行。
- **磁盘与检查点顺序**：单个 I/O 线程按 FIFO 执行预分配、定位写、`fsync`、校验和发布，保证
  “数据落盘 → 同步 → SQLite 提交检查点”的顺序。缓冲区队列达到预算时通过
  `CURL_WRITEFUNC_PAUSE` 对网络施加背压。
- **恢复**：非终态任务重启后重新探测。分片从 `durable_next` 继续；没有强 ETag / Last-Modified
  等可靠验证器时按设计文档保守重启，绝不混合两个资源版本。
- **资源变化**：Range 请求返回 `200`、`Content-Range` 不匹配或验证器变化时，销毁旧代次并从头开始。
- **限速**：写入前向全局与任务令牌桶申请令牌；令牌不足时暂停 easy handle，由 Reactor 定时恢复。
- **发布**：校验通过后在同一文件系统内重命名；默认不覆盖已存在文件，除非显式请求 `overwrite`。

依赖策略：CI 使用系统 libcurl（Linux/macOS）与 vcpkg（Windows MSVC），spdlog、nlohmann/json、
SQLite amalgamation 通过 CMake `FetchContent` 固定版本获取，以便在三种平台上可重复构建。

## 构建

要求 CMake ≥ 3.24、支持 C++20 的编译器，以及 libcurl 开发包。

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

# Windows (PowerShell, vcpkg)
vcpkg install curl:x64-windows-static-md
cmake -S . -B build -A x64 `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_INSTALLATION_ROOT\scripts\buildsystems\vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows-static-md
cmake --build build --config RelWithDebInfo
```

Sanitizer 构建：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCPDM_ENABLE_SANITIZERS=ON
```

GitHub Actions 在 Linux GCC/Clang、macOS AppleClang、Windows MSVC 以及 ASan/UBSan 组合上构建并运行
全部测试，见 [.github/workflows/ci.yml](.github/workflows/ci.yml)。

## 使用

```bash
# 独立进程直接下载（前台显示进度）
cpdm add https://example.com/file.zip --output ./downloads --segments 4

# 启动 RPC 守护进程（默认 127.0.0.1:6800，自动生成令牌）
cpdm daemon --data-dir ./cpdm-data

# 通过 RPC 提交与查询
cpdm add https://example.com/file.zip --rpc --url http://127.0.0.1:6800/jsonrpc --token TOKEN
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
{"jsonrpc":"2.0","id":1,"result":{"taskId":"42"}}
```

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

char *json = NULL;
cpdm_get_snapshot_json(engine, id, &json);
/* ... */
cpdm_free_string(json);
cpdm_destroy(engine);
```

约束与设计文档一致：输入字符串在调用返回前复制；命令成功仅表示请求已被接受；最终结果通过快照/
事件查询；C++ 异常不会穿过 C ABI。

## 测试覆盖

- 状态机全部合法/非法转换
- 分片规划边界、零字节、超大文件不溢出
- 令牌桶与分层限速
- HTTP / libcurl 错误分类、`Retry-After`
- SHA-256 已知向量与流式一致性
- URL 解析、文件名安全化
- 多分片下载 + Range 校验 + 哈希
- 暂停 / 恢复、进程重启后恢复
- 无 Range、未知长度、空资源
- HTTP 错误导致任务失败
- JSON-RPC 鉴权、提交、查询、列表、删除
- C ABI 生命周期

## 设计文档

- [系统概要设计](docs/high-level-design.md)
- [系统架构设计](docs/architecture-design.md)

## 许可证

MIT，见 [LICENSE](LICENSE)。
