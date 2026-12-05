# CPDM 工业级跨平台下载器 — 系统架构设计

版本：0.1 | 状态：设计提案（未实现、未压测）

## 1. 目标与范围

构建独立 C/C++ 下载引擎，提供 IDM 类桌面体验、CLI 和远程控制。首期支持 HTTP/1.1、HTTP/2、HTTPS、HTTP CONNECT、SOCKS5、分段下载、暂停恢复、队列、限速、持久化；FTP/SFTP/BitTorrent、浏览器扩展和媒体捕获作为后续独立模块。不承诺绕过 DRM 或网站访问控制。

## 2. 架构原则与技术选型

| 层次 | 选型 | 理由 |
|---|---|---|
| 核心 | C++20，C17 ABI | RAII、可移植接口 |
| 网络 | libcurl multi socket + libuv | 复用成熟 HTTP/TLS/代理协议实现 |
| TLS | libcurl 所选 TLS 后端（优先 OpenSSL） | 证书验证、SNI、ALPN |
| 持久化 | SQLite WAL | 本地事务与恢复 |
| RPC | JSON-RPC 2.0 over HTTP，后续 WebSocket | 与 GUI/CLI 解耦 |
| GUI | Qt 6 | 跨平台桌面 |
| 日志 | spdlog | 结构化上下文与滚动日志 |
| 构建 | CMake、Conan 2、CTest | 跨平台依赖和测试 |

不自行实现 TLS/TCP 协议栈。自研调度、分段规划、恢复和磁盘写入；libcurl 负责协议和连接池。libuv 负责事件循环，不能同时让两个循环独立管理同一 socket。Qt GUI 在独立进程或独立线程，通过 RPC/事件订阅交互。

## 3. 系统逻辑架构

```mermaid
flowchart TD
  GUI[Qt GUI] --> RPC[RPC / CLI / C ABI]
  CLI[CLI] --> RPC
  RPC --> CORE[Download Engine]
  CORE --> SCH[Task Scheduler]
  SCH --> SEG[Segment Planner]
  SEG --> NET[HTTP Transport / libcurl multi]
  NET --> BUF[Bounded Buffer Queue]
  BUF --> IO[Disk Writer Pool]
  IO --> CP[Checkpoint Coordinator]
  CP --> DB[(SQLite)]
  IO --> FS[(Part Files)]
  SCH --> LIMIT[Bandwidth Controller]
  LIMIT --> NET
  CORE --> OBS[Metrics / Logs / Events]
  NET --> OS[OS / TCP / TLS / Proxy]
```

## 4. 模块边界

| 模块 | 职责 | 禁止事项 |
|---|---|---|
| Engine | 生命周期、命令、事件 | 直接操作 GUI |
| Scheduler | 优先级、公平性、任务/主机配额 | 直接写磁盘 |
| Segment | 区间规划、租约、重试 | 自行建立 TCP |
| Transport | 请求、重定向、TLS、代理、连接复用 | 决定任务完成 |
| Storage | 定位写、预分配、同步、原子发布 | 修改调度状态 |
| Persistence | 任务和检查点事务 | 记录未落盘数据为已完成 |
| Bandwidth | 全局/任务令牌桶、公平分配 | 阻塞事件循环 |
| RPC | 参数校验、认证、错误映射 | 绕过 Engine 状态机 |
| Platform | 文件、路径、锁、系统能力适配 | 泄漏平台类型至公共 ABI |

## 5. 运行与并发模型

一个 Engine Reactor 线程拥有任务状态、curl multi handle 和定时器；所有外部命令进入有界队列。磁盘线程池执行阻塞定位写和 flush；数据库单写线程串行提交事务。工作线程返回带 task_id、generation、segment_id 的完成事件，过期事件不得更新当前任务。暂停/取消须等待写入栅栏，不能仅关闭 socket。队列满时暂停网络接收，低水位恢复；curl 回调不能在未接收数据时报告成功，恢复后可能重新交付暂停的数据。锁不得跨网络回调或磁盘等待持有。

## 6. HTTP 与连接架构

通过 HEAD（可选）及 GET Range: bytes=0-0 探测资源；只有验证 206 和 Content-Range 才启用分段。使用 identity 编码，避免压缩表示与偏移混淆。强 ETag 优先，If-Range 保护恢复；没有可靠验证器时保守重启。200 响应不可写入非零偏移；416 重新探测长度。HTTP/2 多流不等于多 TCP 连接，分别限制连接数和并发流。连接池按目标、代理、认证和 TLS 配置隔离；设置 DNS、连接、低速及整体超时；退避带随机抖动，遵守 Retry-After。HTTP CONNECT 和 SOCKS5/SOCKS5h 分别配置，默认验证证书与主机名。

## 7. 存储与一致性架构

每任务使用同目录唯一 .part 文件，按绝对偏移写入；区间内部串行，区间间不重叠。Linux 可用 posix_fallocate，macOS 可用 F_PREALLOCATE，Windows 使用文件长度设置及可用分配接口；稀疏文件和真实空间预留必须区分，失败按策略降级或停止。POSIX pwrite、Windows 带 OVERLAPPED 偏移的 WriteFile，处理短写及 ENOSPC。

一致性顺序：数据写入 → 文件同步 → SQLite 检查点提交 → 对外确认持久进度。崩溃允许重复下载，禁止跳过未持久化区间。完成时确认全区间覆盖、长度及可选可信 SHA-256，记录 FINALIZING 意图，同文件系统原子发布，随后记录 COMPLETED；启动时对中间状态执行幂等对账。POSIX 尽可能同步父目录；Windows 按平台保证处理重命名，不能宣称所有文件系统具有相同断电语义。

## 8. 调度与带宽

任务级优先级队列 + aging，主机级配额，分片级租约；慢分片可在已确认边界拆分，禁止两个活跃写入者覆盖同一区间。全局与任务级分层令牌桶按实际接收字节计费，使用单调时钟；通过暂停/恢复施加背压。应用层限速不等于网卡瞬时流量硬上限。

## 9. 安全与可观测性

RPC 默认绑定 loopback，随机令牌认证，远程启用需 TLS 和显式授权；限制请求体、批量大小和事件队列。远程 URL 需按策略防 SSRF，重定向重新校验；路径规范化、拒绝目录穿越和不安全符号链接，默认不覆盖。代理密码与认证信息使用系统凭据库，日志隐藏 token、Cookie、URL 敏感参数。指标：吞吐、活跃任务/连接、重试、磁盘队列、检查点延迟、内存、RPC 延迟。日志关联 task_id/segment_id/request_id。

## 10. 非功能目标（待验证）

| 指标 | 初始验收目标 |
|---|---|
| 吞吐 | 本地 1GbE、SSD、无服务端限速时达到单流/多流环境可用带宽的 85% |
| 并发 | 1000 排队任务、32 活跃任务、256 活跃请求上限可配置 |
| 内存 | 核心进程 256 MiB 预算（指定并发及缓冲配置，不含 GUI） |
| 恢复 | 已同步并提交区间不重复下载；默认检查点周期 2 秒，另受 I/O 延迟影响 |
| 稳定性 | 72 小时压力测试，无持续资源增长 |
| 正确性 | 故障注入后文件哈希与源一致 |

## 11. 仓库结构

```text
cross-platform-download-manager/
  include/cpdm/          # 公共 C ABI
  src/engine/
  src/scheduler/
  src/segment/
  src/transport/http/
  src/storage/
  src/persistence/
  src/bandwidth/
  src/rpc/
  src/platform/{windows,posix,macos}/
  src/common/
  apps/{cli,daemon,desktop}/
  extensions/browser/
  tests/{unit,integration,protocol,fault,performance}/
  benchmarks/
  cmake/
  docs/{architecture-design.md,high-level-design.md,adr/}
  CMakeLists.txt
  conanfile.py
  CMakePresets.json
```

## 12. aria2 源码研究路线

参考仓库：https://github.com/aria2/aria2 。以下为研究入口建议，未在本次工作中检出具体版本，文件名与职责需在选定 commit 上核对。

| 主题 | 参考类/文件名关键词 |
|---|---|
| Reactor | DownloadEngine、Command、SocketCore、EventPoll |
| 任务 | RequestGroup、RequestGroupMan |
| 分段 | SegmentMan、Piece、PieceStorage |
| HTTP | HttpRequestCommand、HttpResponseCommand、HttpDownloadCommand |
| 持久化 | DefaultBtProgressInfoFile、SessionSerializer |
| 磁盘 | DiskAdaptor、DiskWriter、FileAllocationIterator |
| TLS/代理 | TLSContext、TLSSession、SocketCore、HttpRequest |
| RPC | RpcMethod、RpcMethodImpl、HttpServerCommand |

研究行为和设计，不直接复制代码。aria2 的 GPL 许可及具体文件许可须在复用前审查；libcurl、Qt、OpenSSL 等依赖也需生成 SBOM 和许可清单。

## 13. 演进路线

M1 单连接 HTTP/HTTPS + CLI；M2 Range、并发、持久化与恢复；M3 调度、代理、限速、RPC；M4 Qt GUI、浏览器扩展、安装包；M5 HTTP/2 优化、长期稳定性和安全审计；M6 可选多协议扩展。每阶段以集成测试和故障注入作为发布门槛。
