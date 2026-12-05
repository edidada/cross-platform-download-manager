# CPDM 工业级跨平台下载器 — 系统概要设计

版本：0.1 | 状态：设计提案 | 配套：architecture-design.md

## 1. 功能范围

新建/批量新建任务、自动命名、分段下载、暂停/恢复/取消、优先级、定时启动、失败重试、代理、限速、进度查询、会话恢复、完整性校验、RPC 控制。取消默认保留临时文件，删除数据必须显式请求。浏览器扩展及 FTP/SFTP/BT 不属于首期验收。

## 2. 核心类及接口

| 类 | 主要接口（概念签名） | 所有权 |
|---|---|---|
| DownloadEngine | add(spec), pause(id), resume(id), cancel(id), snapshot(id) | Reactor |
| TaskScheduler | enqueue(id), dispatch(), release(lease) | Reactor |
| DownloadTask | transition(event), snapshot() | Reactor |
| SegmentPlanner | plan(size), split(range), acquire(), commit() | Reactor |
| HttpTransport | probe(spec), start(request), pause(handle), cancel(handle) | Reactor |
| CurlMultiAdapter | onSocket(), onTimer(), drainMessages() | Reactor |
| DiskWriter | allocate(), writeAt(), sync(), publish() | I/O pool |
| CheckpointCoordinator | barrier(), commitDurable(), recover() | Reactor 协调 DB/I/O |
| TaskRepository | insert(), updateState(), saveCheckpoint(), loadRecoverable() | DB writer |
| BandwidthController | reserve(), charge(), refund(), nextWakeup() | Reactor |
| RetryPolicy | classify(error), nextDelay(attempt) | Reactor |
| RpcDispatcher | authenticate(), validate(), dispatch() | RPC 接入层 |
| EventBus | subscribe(), publish(snapshot) | 有界事件队列 |

接口是设计草案，不是已编译 API。内部采用 Result<T, Error>（C++20 自定义或第三方实现），不依赖 C++23 std::expected。

## 3. 公共 C ABI 草案

```c
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct cpdm_engine cpdm_engine;
typedef uint64_t cpdm_task_id;
typedef struct {
    uint32_t struct_size;
    const char *url;
    const char *output_dir;
    const char *filename;
    uint32_t max_segments;
    uint64_t speed_limit_bps; /* bytes/sec; 0 = unlimited */
} cpdm_task_spec;

int cpdm_create(cpdm_engine **out);
int cpdm_add(cpdm_engine *e, const cpdm_task_spec *spec, cpdm_task_id *out);
int cpdm_pause(cpdm_engine *e, cpdm_task_id id);
int cpdm_resume(cpdm_engine *e, cpdm_task_id id);
int cpdm_cancel(cpdm_engine *e, cpdm_task_id id);
int cpdm_get_snapshot_json(cpdm_engine *e, cpdm_task_id id, char **out);
void cpdm_free_string(char *s);
void cpdm_destroy(cpdm_engine *e);
#ifdef __cplusplus
}
#endif
```

字符串 UTF-8，输入在调用返回前复制；输出由库释放。命令返回表示接收成功，不表示异步动作完成；最终结果通过快照/事件查询。C++ 异常不得跨 ABI。销毁前调用方停止并发 API 调用；销毁内部执行有界关闭流程。正式 ABI 补充导出宏、版本查询、错误码和回调生命周期。

## 4. 任务状态机

```mermaid
stateDiagram-v2
 [*] --> QUEUED
 QUEUED --> PROBING
 PROBING --> ALLOCATING
 ALLOCATING --> RUNNING
 RUNNING --> PAUSING
 PAUSING --> PAUSED
 PAUSED --> QUEUED
 RUNNING --> RETRY_WAIT
 RETRY_WAIT --> QUEUED
 RUNNING --> VERIFYING
 VERIFYING --> FINALIZING
 FINALIZING --> COMPLETED
 COMPLETED --> [*]
```

任意非终态在可取消阶段可进入 CANCELING → CANCELED；FINALIZING 已进入发布临界区时拒绝取消或等待完成。探测、分配、下载、验证失败可进入 FAILED 或按策略进入 RETRY_WAIT。暂停在探测/排队阶段也允许，取消网络请求并等待 I/O 栅栏。所有状态转换由 Reactor 串行执行；重复暂停/恢复按幂等语义处理，非法转换返回冲突。进程重启将非终态重新协调，FINALIZING 单独对账，不直接重新下载。

## 5. 分段下载算法

内部使用半开区间 [begin,end)，HTTP 使用闭区间 bytes=begin-(end-1)。文件 100 MiB、4 分片示例：

| 分片 | begin | end（不含） |
|---|---:|---:|
| 0 | 0 | 26214400 |
| 1 | 26214400 | 52428800 |
| 2 | 52428800 | 78643200 |
| 3 | 78643200 | 104857600 |

默认最小分片 1 MiB，默认最多 8 请求/任务；小文件降低并发。零字节文件直接进入验证；未知长度单流下载。每分片记录 durable_next、written_next、received_next，始终满足 begin ≤ durable_next ≤ written_next ≤ received_next ≤ end。分片内部按序提交写入；动态拆分必须停止旧租约或明确缩短其边界后再发新租约。所有偏移使用 64 位并检查溢出。

## 6. 下载时序

```mermaid
sequenceDiagram
 participant U as GUI/CLI
 participant E as Engine
 participant H as HTTP
 participant D as Disk
 participant P as SQLite
 U->>E: add(spec)
 E->>P: insert QUEUED
 E->>H: probe Range 0-0
 H-->>E: length / validator / range capability
 E->>D: allocate part file
 E->>H: start N ranges
 loop receive chunks
 H-->>E: validated bytes
 E->>D: writeAt(offset, bytes)
 D-->>E: write completion
 end
 E->>D: sync checkpoint barrier
 D-->>E: durable acknowledgement
 E->>P: commit durable offsets
 E->>D: verify and publish
 E->>P: mark COMPLETED
 E-->>U: completion event
```

发布前另有 FINALIZING 意图事务。网络回调验证状态码、Content-Range、资源验证器和响应长度，未验证的数据不进入写队列。暂停时停止新请求，等待已有写入完成并同步检查点；恢复从 durable_next 重新请求。200、错误 206 或资源变化时停止所有旧分片，清理旧代次并重新探测；禁止混合两个版本的内容。

## 7. SQLite 数据模型（初始迁移草案）

```sql
PRAGMA foreign_keys = ON;
PRAGMA journal_mode = WAL;
PRAGMA synchronous = FULL;
CREATE TABLE tasks (
 id INTEGER PRIMARY KEY,
 url TEXT NOT NULL,
 final_path TEXT NOT NULL,
 part_path TEXT NOT NULL UNIQUE,
 state TEXT NOT NULL,
 total_size INTEGER CHECK(total_size IS NULL OR total_size >= 0),
 etag TEXT,
 last_modified TEXT,
 generation INTEGER NOT NULL DEFAULT 0,
 priority INTEGER NOT NULL DEFAULT 0,
 speed_limit INTEGER NOT NULL DEFAULT 0,
 expected_sha256 TEXT,
 error_code TEXT,
 created_at INTEGER NOT NULL,
 updated_at INTEGER NOT NULL
);
CREATE TABLE segments (
 task_id INTEGER NOT NULL REFERENCES tasks(id) ON DELETE CASCADE,
 generation INTEGER NOT NULL,
 segment_id INTEGER NOT NULL,
 begin_offset INTEGER NOT NULL,
 end_offset INTEGER NOT NULL,
 durable_next INTEGER NOT NULL,
 attempts INTEGER NOT NULL DEFAULT 0,
 PRIMARY KEY(task_id,generation,segment_id),
 CHECK(begin_offset >= 0 AND begin_offset <= durable_next
       AND durable_next <= end_offset)
);
CREATE TABLE settings (key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE INDEX idx_tasks_state_priority ON tasks(state,priority,created_at);
```

未知长度任务使用独立单流进度或重启策略，不写入虚构 end_offset。分片无重叠与完整覆盖由事务内业务校验保证；路径占用由 Engine 及平台文件锁保证。URL 可能包含敏感签名，持久化需受权限和凭据策略约束。数据库迁移使用 user_version，单实例锁避免两个 daemon 同时恢复同一目录。

## 8. 恢复及故障处理

| 故障 | 处理 |
|---|---|
| DNS/连接超时、连接重置 | 指数退避 + jitter，默认最多 5 次 |
| HTTP 429/503 | 尊重 Retry-After，降低主机并发 |
| HTTP 401/403/404 | 停止自动盲重试，提示认证或资源错误 |
| HTTP 416 | 重新探测资源长度和验证器 |
| TLS 证书错误 | 失败并提示，不自动关闭验证 |
| 磁盘满/权限不足 | 停止接收，保留已提交检查点，用户修复后恢复 |
| 进程崩溃 | 从已提交 durable_next 恢复，未提交数据允许覆盖 |
| 临时文件缺失或损坏 | 不信任数据库进度，重启或显式报错 |
| 最终文件已存在 | 默认拒绝覆盖；对 FINALIZING 意图核验后幂等完成 |
| 哈希不匹配 | 禁止发布，保留诊断信息 |

强 ETag 与 If-Range 优先；Last-Modified 只有满足可靠验证条件才可使用，否则保守重启。恢复时检查文件身份、长度、区间和代次；文件长度本身不能证明稀疏区间已经写入。检查点可扩展区间校验和以发现本地损坏。

## 9. TCP、TLS 与代理

libcurl multi socket 由 libuv poll/timer 驱动，所有 easy handle 生命周期在 Reactor 管理。默认连接超时 10 秒、低速阈值 1 KiB/s 持续 30 秒（主动限速/暂停时需避免误判）；总超时按任务配置。启用 keep-alive、连接复用及 HTTP/2 协商。TLS 验证 peer/host，使用系统或明确配置的 CA。代理支持 HTTP、CONNECT、SOCKS5、本地 DNS 与 SOCKS5h 远程 DNS；凭据不进入日志。跨源重定向不得转发敏感认证头。

## 10. 调度与限速参数

| 配置 | 默认建议 |
|---|---:|
| max_active_tasks | 8 |
| max_requests_global | 64 |
| max_requests_per_host | 8 |
| max_segments_per_task | 8 |
| disk_workers | 4 |
| buffer_budget | 64 MiB |
| checkpoint_interval_ms | 2000 |
| retry_max | 5 |
| global_limit_bytes_per_sec | 0（不限速） |

令牌桶使用单调时间补充令牌，容量按可配置 burst 时间确定；全局及任务配额均满足才能接收。公平调度按权重分配，避免低优先级永久饥饿。curl 暂停回调重放数据时只计费一次；缓冲不足与限速同时存在时须等两个条件均解除才恢复。

## 11. JSON-RPC 2.0

默认 HTTP POST /jsonrpc，loopback:6800（可配置），Authorization: Bearer token。采用 cpdm 命名空间，不宣称兼容 aria2 RPC。

| 方法 | 参数 | 结果 |
|---|---|---|
| cpdm.add | url, options | taskId |
| cpdm.pause/resume/cancel | taskId | accepted |
| cpdm.remove | taskId, deleteFiles | accepted |
| cpdm.getStatus | taskId | snapshot |
| cpdm.list | state, cursor, limit | items, nextCursor |
| cpdm.setOptions | taskId, options | accepted |
| cpdm.getGlobalStats | 无 | counters |
| cpdm.setGlobalOptions | options | accepted |

```json
{"jsonrpc":"2.0","id":1,"method":"cpdm.add","params":{"url":"https://example.com/file.zip","options":{"maxSegments":8}}}
```

```json
{"jsonrpc":"2.0","id":1,"result":{"taskId":"42"}}
```

ID 使用字符串避免 JavaScript 64 位精度损失。标准错误 -32700/-32600/-32601/-32602/-32603；业务错误 -32001 任务不存在、-32002 状态冲突、-32003 配额不足。认证失败在 HTTP 层拒绝。通知无 JSON-RPC 响应；批处理逐项校验并限制大小。RPC 写命令以持久化任务创建成功为 add 成功条件。

## 12. GUI 与 CLI

Qt 主窗口：任务列表、分类、进度/速度/ETA、分片详情、日志、代理设置、限速、计划队列。GUI 只消费快照，禁止直接访问 SQLite。CLI 子命令：add、list、status、pause、resume、cancel、remove、config、daemon。后续浏览器扩展使用 Native Messaging 或受认证的本地接口，显式用户授权传递 Cookie，避免开放无认证 localhost 控制端口。

## 13. 测试与验收

| 测试 | 验收 |
|---|---|
| Range 200/206/416、错误 Content-Range | 不发生错误偏移写入 |
| ETag 变化、重定向、未知长度、空文件 | 不混合资源版本 |
| 4 GiB 以上文件、短写、磁盘满 | 无整数溢出、错误可恢复 |
| kill -9 / 强制结束、检查点前后故障 | 恢复后 SHA-256 一致 |
| 发布前后崩溃 | 幂等对账，不误覆盖 |
| TLS 无效证书、代理认证、SOCKS DNS | 正确失败或连接 |
| 暂停/恢复/取消并发 | 无陈旧回调写入、无死锁 |
| 限速与公平性 | 稳态误差目标 ±5%，明确测量窗口及 burst |
| RPC 越权、SSRF、路径穿越 | 拒绝非法请求 |
| 72 小时压力、ASan/UBSan/TSan | 无已知泄漏、越界、数据竞争 |

CI：Windows MSVC、Linux GCC/Clang、macOS AppleClang；使用可控本地 HTTP 测试服务注入异常响应、延迟、断连和资源变化。FreeBSD 后续加入矩阵。性能指标需记录硬件、网络、文件大小、并发数和 TLS 配置。

## 14. 实施顺序与待决事项

先实现单流、状态机、定位写和协议测试，再实现多分片、恢复、限速和 RPC，最后 GUI。待详细设计确定：数据库迁移策略、文件锁和 Windows 发布语义、缓冲区所有权、具体 libcurl/libuv 版本、RPC 事件协议、安装升级与签名方案。本文没有实际编译、运行或验证 aria2 当前源码；所有接口、默认参数和指标均为待评审提案。
