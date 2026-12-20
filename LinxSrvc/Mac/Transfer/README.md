---
TITLE: FileTransfer
---

macOS 局域网传输应用 —— FTF 文件互传 + KCP 局域网聊天，底层 C++ 协议引擎 + 上层 SwiftUI 界面。

- [架构](#架构)
- [协议 (FTF)](#协议-ftf)
- [构建](#构建)
- [使用](#使用)

## 架构

```text
                 ┌────────────────────────-─┐
                 │  SwiftUI Views           │
                 │  Views/ContentView.swift │
                 ├───────-──────────────────┤
                 │  @MainActor              │
                 │  Core/TransferCore.swift │
                 ├───────────-──────────────┤
        C Bridge │  include/TransferBridge.h│  extern "C"
                 │  TransferBridge.cpp      │
                 │  include/ChatBridge.h    │  extern "C"
                 │  ChatBridge.cpp          │
                 ├─────-────────────────────┤
                 │  TransferEngine.h / .cpp │  POSIX socket
                 │  include/CommLogger.h    │  FTF protocol
                 │  Chat/LanMessenger       │  KCP over UDP
                 │  Chat/KcpSocket (+ikcp)  │  LAN chat
                 └────────────────-─────────┘
```

| 层 | 文件 | 职责 |
|----|------|------|
| **引擎** | `TransferEngine` | POSIX socket 服务器/客户端，FTF 协议编解码，多客户端并发接收 |
| **聊天引擎** | `LanMessenger` / `KcpSocket`（`Chat/`，内嵌 ikcp） | UDP 广播发现 + KCP 可靠消息：信标收发、分片重组、ACK/超时重发；单 socket 0.0.0.0，每对端一个 KCP 会话 |
| **桥接** | `TransferBridge` | C API，封装 C++ 类为 `FT_Handle`，回调带 `void*` |
| **聊天桥接** | `ChatBridge`（`include/ChatBridge.h`） | C API `ft_chat_*`，事件以 3 字符动词（`PCL`/`MLN`/`MRT`…）经单一 sink 推给 Swift |
| **封装** | `TransferCore`（`+Engine` / `+Sending` / `+Callbacks` / `+Discovery` / `+Chat`） | `@MainActor` 类，按职责拆成多个扩展文件；通过 `Unmanaged` 把 Swift 实例传给 C 回调 |
| **发现** | `TransferCore+Discovery` | 客户端监听 UDP 信标，维护 `discoveredServers`（服务端广播由引擎在 `startFtfServer` 时自动启停，开关改动即时生效） |
| **聊天** | `TransferCore+Chat` | 聊天生命周期、事件解析与气泡状态机（发送/送达/失败/重试）、图片压缩到 256KB base64 上限 |
| **界面** | `ContentView` | 四标签页：Server / Client / Chat / History，拖放文件，进度条 |
| **模型** | `TransferModels` / `ChatModels` | `TransferTask`（传输状态机）、`ReceivedFile`、`DiscoveredServer`、`RoleStatus`（Server/Client 双角色状态文本）；`ChatPeer`、`ChatMessage`（气泡）、`ChatEvent`（动词解析） |
| **工具** | `UtilityExtensions` | `formatBytes()`、`timeFormatter` |

## 协议 (FTF)

- 魔数：`'F','T',0xF0+version,0x00`（v1 → `0xF1`），版本不同不互通
- 头：64 字节，大端序
- 分片：256 KB
- 默认端口：`8800`

| 命令 | 含义 |
|----|------|
| 1 | 请求传输 |
| 2 | 响应：push 回显 `CMD_RESPONSE` 即接受；pull 以 `event=1`（`RESP_ACCEPT`）标记接受，`event!=1 && fileSize==0` 为拒绝 |
| 3 | 数据分片 |
| 4 | 完成 |
| 5 | 取消 |
| 6 | 删除取消残留的半截文件 |

### LAN 自动发现（广播 / 组播）

服务端每 3s 向配置的 UDP 端点发信标通告 TCP 端口。**Server 页齿轮 → Broadcast on LAN** 即时开关；
**Discovery IP / UDP** 可改收发端点，填 `224.x–239.x` 即组播，默认端点
`239.255.88.1:8801`（组播，同时发 `255.255.255.255` 全网广播兜底），
改动即时重启收发。设置持久化。客户端监听同一端点，点击发现的设备即连接，
列表把 IP 和端口分两行显示。

信标格式（以 `\n` 结尾）：`FTF-DISCOVER <版本> <TCP端口>`。
监听方用来源 IP 加载荷端口连接，如 `FTF-DISCOVER 1 8800`。
Android 端 JNI 需用同一格式，改动须同步两端。

### LAN 聊天（KCP over UDP）

独立的 UDP 聊天栈，与 FTF 文件传输互不依赖：发现端口 `39001`，
聊天端口 `39000`（Chat 页右侧控制栏可改，改动须重启聊天生效）。

- 发现：每 1s 向发现端点广播信标（起点连发 3 条抗丢），
  `WAN|selfId|device|chatPort`；收到陌生对端后单播回 `WRP|...`。
  45s 没再收到即剔除；端点默认 `239.255.88.2` 组播（信标每次发全局广播，
  能解析本机 IP 时另发 /24 广播，并单播已知对端），可填组播/单播地址。
- 消息：KCP（vendored [skywind3000/kcp](https://github.com/skywind3000/kcp)）
  提供 ARQ 可靠性，单 socket 服务所有对端，每「地址+conv」一个会话。
  整条 ≤32 KB：`WMS|type|id|device|ip|port|selfId|body`
  （type `C`=文本、`I`=图片、`V`=语音，均需 ACK；`A`=ACK 本身不再被确认）；
  更大走分片 `WFR|type|id|seq|total|device|ip|port|selfId|chunk`
  （≤64 片，30s 组装超时）。
- 可靠性：普通消息等 ACK 3s，图片与语音 15s，失败后隔 1.5s 重发，最多 3 次；
  按 `selfId:id` 去重（无 selfId 时退化为 `ip:id`）。失败的气泡可在原地重试或放弃。
- 图片：JPEG base64 ≤256 KB，Swift 侧用 ImageIO 按
  边长 1024/800/640/480 × 质量 0.8~0.5 网格逐级压缩，取首个落入上限的结果
  （HEIC/PNG 等一律转 JPEG，全部超限则发送失败）。
- 事件（C 桥 → Swift，非线上格式）：Peer `PCL`/`PAD`/`PDL`（清空/加入/移除），
  消息 `MLN`/`MST`/`MSI`/`MSA`/`MDV`/`MUD`/`MSF`/`MRT`/`MRI`/`MRA`
  （监听就绪/发送文本/发送图片/发送语音/送达/未确认/发送失败/收到文本/
  收到图片/收到语音）。
  Android 端（Device2Device 的 `app/src/main/cpp/socket/LanMessenger`）实现同一套
  动词与常量，手机 ↔ Mac 可直接互聊；改线上格式须同步两端。

### 测试（命令行）

```bash
./build_app.sh test
.build/test/transfer serve -p 8800 -i en0 &
.build/test/transfer discover -i en0
.build/test/transfer serve -g 239.1.2.3 -u 8901 -i en0 &
.build/test/transfer discover -g 239.1.2.3 -p 8901 -i en0
```

`-i` 绑网卡，`-g` 指定组播地址，`serve` 的 `-u` / `discover` 的 `-p`
指定 UDP 端口；发现对端后打印 `discovered peer <ip>:8800`。

### 与 Device2Device（Android）互通

同一套 FTF 协议的 Android 端实现见 GitHub 仓库
[Device2Device](https://github.com/tsymiar/Device2Device)
（JNI 层的 `FileMsgSocket`，前台/后台服务收发）：协议头与本引擎 `TransferEngine.h`
逐字段对齐——64 字节大端头、魔数、命令字 1~6、默认端口 8800 完全一致，
手机 ↔ Mac 在局域网内可直接互传。两端无编译依赖，靠人工保持同步：
修改 `TransferEngine.h` 的协议字段时，必须同步对端的 `FileMsgSocket.h`。

## 构建

要求 macOS 13+ / Swift 5.9（`Package.swift` 里两个 target：
`FileTransferCore` 静态库 → `FileTransferMac` 可执行）。

```bash
cd LinxSrvc/Mac/Transfer
swift build -c release   # 只编译
./build_app.sh test      # 编译 C++ 引擎 + CLI 测试程序（Linux 也可用）
./build_app.sh app       # macOS：打出 FileTransferMac.app 并做 ad-hoc 签名
./build_app.sh           # auto：macOS 走 app，Linux 走 test
./build_app.sh clean     # 清理 .build 与 .app
```

App 图标在 `Resources/AppIcon.icns`（源图 `Resources/AppIcon.png`），
`build_app.sh app` 会把它拷进 bundle 并写入 `CFBundleIconFile`。

也可以用 Xcode 打开 `Package.swift` → 选 `FileTransferMac` scheme → Run。
注意裸二进制 / Xcode Run 不带 `.app` 的 `Info.plist`，本地网络权限声明
（`NSLocalNetworkUsageDescription`）只在 `build_app.sh app` 生成的 bundle 里，
因此访问 `192.168.x.x` 请优先用打包后的 `.app`。

> Linux 上**无法**编译 SwiftUI 目标（缺 SwiftUI / AppKit / Combine），但 C++ 引擎可完整编译链接：
> `./build_app.sh test` 产出 `.build/test/transfer`（`serve` / `send` /
> `pull` / `del` / `discover` 子命令，`serve` 是默认值可省略），可直接与
> Device2Device 手机端互传做对端测试。
> CLI 不包含聊天子命令，KCP 聊天应用在 macOS/Android App 中。

## 使用

### 接收文件

1. 切换到 **Server** 标签页
2. 确认本机 IP 和端口（默认 8800）
3. 应用启动时已按默认端口自动监听；若先前点过 STOP，再点 **Start Listening**
   （默认同时开启 LAN 广播，对端可自动发现本机）
4. 对端设备连接到显示的 IP:Port 即可发送文件

### 发送文件

1. 切换到 **Client** 标签页
2. 连接目标设备，二选一：
   - **自动发现**：保持 **Start listening** 开启，在发现的设备列表里点某行直接连接；
   - **手动输入**：填写目标 IP 和端口后点 **Connect**
3. 拖放文件到虚线区域，或点击 **Select Files…**

### 取消与删除

传输中的文件可点击 `Cancel` 中止；GUI 下半截文件会保留在对端，需在 Client 页
点删除按钮显式删除（CLI 的 `cancel_ms` 流程会自动请求删除）。History 页右键
未完成任务行 → `Delete` 单条删除（传输中的行须对端离线），`Clear` 只清理已完成
和非进行中的记录。

### 聊天

1. 切换到 **Chat** 标签页，点击 **Start**（状态变为 Listening，头部显示 `udp/<端口>`）
2. 左侧 Peers 列表出现对端后点击选中
3. 输入框打字回车发送；或点输入框右侧内嵌的 **麦克风** 按钮语音输入（见下）；或把图片拖到聊天区（自动压缩为 ≤256KB 的 JPEG）
4. 气泡状态：发送中 → 送达 / 失败；失败的可点击重试或放弃
5. 在别的标签页收到消息时：默认自动跳到 Chat 页（可关，改为系统通知，
   通知正文可隐藏为 "sent a message"），点通知也会打开 Chat 页
6. `Refresh` 立即广播并重推对端表，`Clear` 清空聊天记录

### 语音输入（Chat 页）

输入框右侧内嵌的 **麦克风** 按钮提供语音转文字，基于 Apple Speech 框架（无第三方依赖）：
1. 确保 Chat 已 **Start** 且已选中对端（麦克风按钮才会启用）
2. 点麦克风开始，说话时实时文字填入输入框（显示红点 `Listening…`）
3. 再点麦克风停止，文字保留供你确认/编辑，**不会自动发送**；确认后回车或点发送
4. 识别语言在 **Chat 页右侧控制栏 → Voice input → Dictation language** 选择，持久化
5. 优先使用**端侧识别**（设备支持时），离线也能用；不支持时需联网

权限：首次点麦克风会弹麦克风 + 语音识别授权弹窗，**两者都要允许**。错过弹窗时到
系统设置 → 隐私与安全性 → 麦克风 / 语音识别 里勾选 FileTransfer。
限制：仅 macOS 13+；`.app` 由 `build_app.sh app` 打包（含权限声明），裸二进制/Xcode Run 无 `Info.plist`，
可能拿不到授权弹窗，语音输入请优先用打包后的 `.app`。

### 语音消息

除语音转文字外,还可以直接发送录音:

1. 点输入框旁的 **声波图标**(waveform)开始录音——两个语音功能共用麦克风,开始录音会自动停止转写
2. 再次点按(红色停止图标)即发送;点状态行的 **Discard** 丢弃;录满 **30 秒**自动发送
3. 对方收到带播放按钮的气泡:点 ▶ 播放、⏸ 停止,波形条随播放进度点亮
4. 发送失败的语音消息和其他消息一样可以重试

录音为 AAC(16kHz 单声道 32kbps),30 秒约 120KB,走与图片相同的 256KB 协议上限;接收端的时长按比特率估算显示。协议层为音频新增了 `V` 消息类型(MSA/MRA 事件),旧版本对端会把它显示为乱码文本,建议两侧都更新到本版本。

### 文件写入位置

接收到的文件保存到 `~/Downloads/FileTransfer/`（默认，持久化于 UserDefaults）。文件名保持原名，
同名时在扩展名前追加 `-1`、`-2` 等序号，不覆盖已有文件；文件名过长会自动预留序号空间以符合 `NAME_MAX`。
保存目录可为任意形式（相对/绝对、带或不带结尾分隔符），引擎内部统一规范化。
修改入口：**Server 标签页右上角齿轮** → `Receive Location` + `Choose…`，选择后立即对正在监听的引擎生效。

### 设置项分工

| 入口 | 内容 |
|------|------|
| Server 页齿轮 popover | 指数退避开关、`LAN 广播开关`、**Discovery IP / UDP**（信标收发端点）、文件保存路径 |
| Chat 页右侧控制栏 | 设备名 **Name**、聊天端口（默认 `39000`）、发现端口（默认 `39001`）、**Discovery addr**（默认 `239.255.88.2` 组播）、**Voice input → Dictation language**（语音识别语言）、新消息自动跳 Chat 页开关、通知隐藏正文开关；端口/地址改动须重启聊天生效，全部持久化 |
| Client 面板（未连接时） | **局域网发现开关**（Start/Stop listening）+ 发现的设备列表，点击即连接 |
| ⌘, 设置窗口 | 默认端口（预填 Server/Client 端口字段，改动即时生效，默认 `8800`）、是否显示日志控制台（默认开） |

### macOS「本地网络」权限（连不上时先看这里）

局域网传输需要 **本地网络（Local Network）** 权限：`localhost` 不受限，但访问 `192.168.x.x`
未授权时 `connect()` 会直接返回 `EHOSTUNREACH`（*No route to host*）。
聊天（UDP `39000`/`39001` 收发与组播/广播发现）同样受此权限约束。

- `Info.plist` 已声明 `NSLocalNetworkUsageDescription`（由 `build_app.sh` 生成），
  首次连接时系统会弹窗，**两端都要允许**；
- 若错过弹窗：系统设置 → 隐私与安全性 → 本地网络 → 勾选 FileTransfer；
- `.app` 用 ad-hoc 签名（`codesign --force --deep --sign -`），重打包后若仍被拒，
  再确认防火墙允许入站。

报错 errno 速查：`ECONNREFUSED`=端口没监听；静默丢包=poll 超时；`EHOSTUNREACH`=权限/链路问题。
