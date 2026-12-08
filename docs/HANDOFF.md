# 交接说明：继续优化 bridge.exe / spoof.dll

写给下一个接手的人（另一个 pi 会话）。目标：让 pi（以及任意 TUI）在 **Windows 7 + mintty** 下跑得更好，
改动范围就是本仓库的 `bridge.c` 和 `spoof.c`。

先读这一页，再动手；第 11 节的铁律是踩过的坑，违反了会直接把用户正在用的 pi 会话弄断。

## 0. 最近一次改动（2026-12-08，P1：把过滤搬进 spoof）

对应提交 `e06a014`（代码）+ 紧随其后的文档提交。

* `bridge.c` 不再是中转：**不再建管道**，把 stdin/stdout/stderr 复制成可继承句柄交给子进程，
  挂起启动 → 建尺寸映射 → 注入 → 恢复，然后等退出并返回子进程的 exit code。
  `copy_thread` / `filter_replies` / `filter_flush` 整段删掉。
* `spoof.c` 接管输入：`reader_thread` 先过过滤状态机（搬过来的同一套规则），再 UTF-8 解码，
  再 `SetEvent(g_in_event)`。平时阻塞 `ReadFile`（零轮询），只在"裸 ESC / 缺终结符的 CSI"
  时切成 2 ms 轮询、30 ms 空闲冲刷（见第 6 节）。
* 顺带：`spoof.c` 的 `dbg()` 改成写 `%TEMP%\spoof.log`（以前硬编码 `C:/Users/yuki/...`）；
  `build.sh` 多了两个测试工具；`tools/probe-stdin.sh` 会一起打印 spoof 的过滤决策。
* 新增测试工具：`tools/send.c`（按 `#pid` 发文本/按键/点击/拖拽/hover/resize）和
  `tools/shot.c`（PrintWindow 截屏），用法见第 10 节。
* 已经部署：`bridge.exe 4a8607a3…` / `spoof.dll 12e88b99…`，备份 `*.bak-160120`（管道版）。
* 已验证：`probe-stdin.sh` 6 用例；真 mintty pty 下（`tools/ptyprobe.js`）打字/裸 ESC/中文
  UTF-8/DA1+OSC 回复丢弃/hover 丢弃/拖拽选择/resize 事件/退出无残留；真 pi 窗口渲染与输入正常。
* 遗留：第 9 节 P8（`stty` 崩溃重试）和 P9（终端消失后 node 不退）；两者**都是旧版就有的**。

---

## 1. 为什么有这套东西

* Windows 7 **没有 ConPTY**（Windows 10 1809 才有）。
* mintty 给子进程**没有 Win32 控制台**（只有一个隐藏控制台，`GetConsoleMode` 都失败）。
* pi 的 `node.exe` 是**原生 Win32 程序**：只有 `GetFileType/GetConsoleMode/…` 说"这是控制台"，
  它才会进 TUI 模式（`process.stdout.isTTY === true`、`setRawMode` 可用）。

所以链路是：**注入 `spoof.dll` 伪装控制台 + `bridge.exe` 起进程/注入/报尺寸**。
2026-12-08 起 bridge 与子进程之间**没有管道了**：子进程直接继承 mintty 的 pty 句柄，
过滤/解码都在 spoof 里做（见第 5 节），bridge 退化成一个 injector（P1）。

```
mintty (cygwin pty)
   │  stdin/stdout 直接继承（没有管道、没有字节泵）
   ▼
bridge.exe ── 建共享映射、CreateProcess(node, 挂起) ──► 注入 spoof.dll ──► Resume
   │  只跑 `stty size` 轮询（每 500 ms）写共享映射；等子进程退出并返回它的 exit code
   ▼
node.exe (+ spoof.dll: fake file/console API、读 stdin、过滤回复、UTF-8 解码、尺寸事件)
```

`spoof.dll` 只 hook 子进程里**已加载模块**的 IAT（node.exe 自身），所以它只对"console 调用在
exe 自己的导入表里"的程序有效——Cygwin/MSYS 程序不满足（见 zellij 仓库的
`zellij-server/win/pty-helper/README` 说明），那是另一套方案。

---

## 2. 当前部署（`C:\3rd_part\bin\`）

| 文件 | 说明 | md5（2026-12-08 16:06 部署） |
|---|---|---|
| `bridge.exe` | 本仓库 `build.sh` 产物（injector，源码见第 4 节） | `4a8607a3…` |
| `spoof.dll` | 同上（注入用；输入过滤在这里，见第 5 节） | `12e88b99…` |
| `pi` | 启动脚本：`stty raw -echo`、`VTTY_STTY`、`PI_TUI_ESC_TIMEOUT=100` | 1572 B |
| `*.bak-160120` | **回滚点**：最后一个管道版（旧架构），拷回来就能退回去 | — |
| `*.bak-160549` | 中间产物（P1 第一版，只差一个 include），可删 | — |

**md5 不可用于判断版本**：PE 头里有构建时间戳，每次 `build.sh` 都会不同；要看源码/commit。

部署方式（**运行中的 exe 被锁，不能直接覆盖**；`bridge.exe` 和 `spoof.dll` 要**一起**换，
两者协议变了就没法混搭）：

```sh
cd /tmp && python - <<'PY'
import os, time
stamp = time.strftime('%H%M%S')
for name in ('bridge.exe', 'spoof.dll'):
    src = r'D:\git2\codebuddy\vtty\%s' % name
    dst = r'C:\3rd_part\bin\%s' % name
    data = open(src, 'rb').read()
    if os.path.exists(dst):
        os.rename(dst, dst + '.bak-' + stamp)
    open(dst, 'wb').write(data); os.chmod(dst, 0o755)
    print('deployed', dst, len(data))
PY
```

部署后旧进程不会被替换：**必须重启 pi（新开一个 mintty 跑 `pi`）才生效**。

---

## 3. 构建

```sh
cd /d/git2/codebuddy/vtty && ./build.sh     # spoof.dll + bridge.exe + tools/{key,send,shot}.exe
```

* MinGW-w64 gcc：`/c/mingw64/bin/gcc`（**不是** cygwin/msys 的 gcc）。
* 源码是 **CRLF**；用脚本改代码要先 `raw.replace('\r\n','\n')`，写回时再换回 CRLF，否则会整文件 diff。
  （`docs/HANDOFF.md`、`build.sh`、`tools/*.sh` 是 LF，只有 `.c` 是 CRLF。）
* `bridge.c` ~390 行、`spoof.c` ~790 行，单文件、无依赖，改完 5 秒编译。

---

## 4. 代码地图：`bridge.c`（injector，不碰字节）

| 段 | 作用 |
|---|---|
| `dbg()` | 只在 `VTTY_DEBUG=1` 时写 `%TEMP%\bridge-debug.log`（**不要写 stderr**，stderr 就是终端） |
| `dll_next_to_me` / `inject` | 找 `spoof.dll`、`OpenProcess`+`VirtualAllocEx`+`CreateRemoteThread(LoadLibraryW)` |
| `dup_inherit` / `inherit_std_handles` | 把 stdin/stdout/stderr 复制成**可继承**的副本交给子进程（Cygwin 给的句柄不一定可继承，duplicate 时才显式置位；原句柄的 flags 不动） |
| `find_stty` / `read_pty_size` | 用 `stty size` 读 pty 尺寸（原生进程只能**读** termios，不能写）；`VTTY_STTY` 覆盖 |
| `publish_size` | 写共享映射 `Local\vtty-size-<child pid>`（spoof 读它）+ 设 `COLUMNS/LINES` 环境（spoof 加载时读）+ 可选 `VTTY_SIZE_FILE` |
| `size_setup` / `size_thread` | 启动时定初值；每 500 ms 重新读 pty，变化时 `publish_size`（**这是 bridge 唯一还在搬运的东西**） |
| `main` | 写"关闭鼠标/焦点/括号粘贴上报"序列 → **丢弃 pty 里残留的输入**（上一个程序留下的，TUI 会把它当文本画出来）→ 复制 std handles → `CreateProcess(SUSPENDED)` → `size_setup` → `inject` → `ResumeThread` → 等子进程 → 返回**子进程的 exit code** |

没有 `copy_thread`、没有 `filter_*`：这些已经搬进 `spoof.c`（P1，2026-12-08）。

---

## 5. 输入过滤的现状（有意为之，别轻易放宽）

> 2026-12-08 起这段逻辑在 `spoof.c`（`filter_replies` / `filter_flush`，由 `reader_thread` 调用），
> 规则一条没改。原因是 bridge 不再看字节了：子进程直接拿 pty，spoof 是输入流唯一的读者。

| 规则 | 原因 |
|---|---|
| **丢** `CSI …R`(DSR) / `CSI …c`(DA1) / DCS / OSC 回复 | 见下方"DA1 哨兵"；`VTTY_KEEP_REPLIES=1` 关闭本规则（调试用，会重现泄漏） |
| **丢** 鼠标 hover `ESC[<35;x;yM`（motion 位 + 按钮码 3） | `?1003h` 打开后每个像素一条；行式输入框（pi 的 search/rename）会把它们当文本插入，并把 ESC 淹没。点击/拖拽(32..34)/滚轮保留；`VTTY_KEEP_MOTION=1` 关闭本规则 |
| **裸 ESC** 空闲 30 ms 后放行 | 状态机为了判断"是不是回复"会挂起 ESC，而 Esc 键后面永远不会再来字节 |
| 其余全部原样直通 | 方向键、Alt 组合、粘贴标记、kitty 序列等 |

两条硬约束（各自都是一轮 bug 换来的）：

1. **空闲冲刷只能处理裸 ESC**。曾经把"刚开始的 OSC"也当垃圾丢掉，于是 OSC 头没了、载荷
   （`;rgb:bfbf/bfbf/bfbf`）被当文本送进编辑器。现在 CSI/OSC/DCS 的中间状态**永不**因空闲而丢弃。
2. **不能把回复放行**。颜色查询是"OSC 10/11 + OSC 4×16 + DA1"打包发出的，应用普遍把 **DA1 当结束哨兵**、
   收到就丢弃待处理查询（pi: `tui.ts` `consumeTerminalColorResponse` 里 `pendingTerminalColorQueries.shift()`）。
   而 mintty **先**答 DA1（本地即时），颜色回复走得慢 → 回复落在哨兵之后 → 应用当普通输入 →
   编辑器里出现 `11;rgb:0000/0000/0000`。实测日志（`spoof.log` 的 `deliver` 行）就是这个顺序。
   → 丢掉回复让应用走 fallback（默认调色板），最稳。

---

## 6. 代码地图：`spoof.c`

| 段 | 作用 |
|---|---|
| `patch_all` / `patch_module` | 遍历已加载模块，按导入名替换 IAT 槽位。hook 名单（以 `patch_module` 为准）：`GetFileType` `GetConsoleMode` `SetConsoleMode` `GetConsoleScreenBufferInfo` `GetConsoleCursorInfo` `SetConsoleCursorInfo` `GetNumberOfConsoleInputEvents` `WriteConsoleW/A` `ReadConsoleW/A` `ReadConsoleInputW` `WriteConsoleInputW` `CreateFileW/A`(CONIN$/CONOUT$) `DuplicateHandle` `RegisterWaitForSingleObject`（**没有** `CloseHandle`） |
| `is_ours` / `remember` | 只对"我们的"句柄做伪装（std handles、`CONIN$` 复制品、`DuplicateHandle` 出来的副本、`g_in_event`）；没有 `forget`，句柄表只增不减（上限 16） |
| `in_setup` / `reader_thread` / `in_decode` | 一个线程读 stdin（现在是 pty 本身），UTF-8 解码进 `g_inbuf`，用 `g_in_event` 唤醒消费者；`in_setup` 还读 `VTTY_KEEP_REPLIES`/`VTTY_KEEP_MOTION` |
| **`filter_replies` / `filter_flush` / `in_wants_timeout`** | 第 5 节的过滤状态机，从 bridge 搬过来的；`reader_thread` 先过滤、再解码、再唤醒 |
| `in_deliver` | 拿着 `g_in_lock` 进 `in_decode` + `SetEvent(g_in_event)`（过滤/冲刷/普通读取三条路径共用） |
| `fake_read_input_w` | 每次调用最多返回 `len` 条记录，**一个 UTF-16 单元一条 KEY_EVENT**（libuv 需要）；尺寸变化时先插一条 `WINDOW_BUFFER_SIZE_EVENT` |
| `fake_register_wait` | libuv 在"控制台"句柄上 `RegisterWaitForSingleObject`，改成等我们的 event |
| `size_attach` / `size_watch_thread` | 打开 bridge 建的共享映射 `Local\vtty-size-<pid>`，供 `fake_sbi` 报告尺寸 + 变更时发 resize 事件 |
| `fake_write_w/a` | 写回之前把 UTF-16 转 UTF-8（保持 UTF-8 字节流；文件描述符是 pty 或普通管道都一样） |
| `DllMain` | 解析真实 API 指针 → `patch_all()` |

已知局限（优化候选，见第 9 节）：输入是**逐字节 KEY_EVENT**（libuv 每字节一次 `data` 事件）；
cooked 模式的 echo 仍默认开启；只 patch 加载时刻已存在的模块。

### `reader_thread` 的两种模式（自己改之前先读）

* 平时是**阻塞 `ReadFile`**：没有输入时零 CPU，也没有轮询。
* 只有当过滤器手里握着"沉默即可定性"的东西（`rp_state==1` 裸 ESC、`rp_state==2` 掉了终结符的 CSI）
  才切成 `PeekNamedPipe` + 2 ms 轮询，空闲 ≥ 30 ms 就 `filter_flush()`，然后回到阻塞。
  → 代价只有按 Esc 那一下；OSC/DCS 的部分状态**永不**因空闲而丢（第 5 节硬约束 1）。

---

## 7. pi 侧的事实（改之前先看）

| 位置 | 事实 |
|---|---|
| 源码 | `/d/nodejs/pi`（`packages/tui/src`, `packages/coding-agent/src`） |
| 运行时 | `D:\npm-global\node_modules\@earendil-works\pi-coding-agent\dist\bundle\{cli.js,chunks/}` |
| `packages/tui/src/stdin-buffer.ts` | 输入的字节→键解析。`escapeTimeout`（默认 **10 ms**，`PI_TUI_ESC_TIMEOUT` 覆盖）、序列超时 50 ms；**每次 `process()` 都会清掉挂起的定时器** → 只要有别的字节持续进来，裸 ESC 永远等不到超时（这就是鼠标 hover 洪泛时 Esc 失效的原因） |
| 同上 `TERMINAL_REPLY_HEADER_PATTERN` | 只对 `OSC 10/11/4/7501`、`DCS P>|`、kitty `_G…;` 这类"回复头"等终结符；其他 `ESC` 走超时判定 |
| `packages/tui/src/tui.ts` `queryTerminalColors` | 打包发 `OSC10? OSC11? OSC4;0..15? DA1`；`pendingTerminalColorQueries` 只在**收到 DA1** 时 `shift()`；超时后 `deliver = onLateReply`（条目仍在，所以之后的回复还能被吞掉） |
| `packages/tui/src/terminal.ts` `resolveEscapeTimeoutMs` | `PI_TUI_ESC_TIMEOUT` → 否则 SSH 100 ms → 否则 10 ms |
| `packages/coding-agent/src/modes/interactive/components/session-selector.ts` | `/resume` 的列表：`tui.select.cancel`(= **escape / ctrl+c**) 退出；rename 输入框里同键只取消重命名；**搜索框会把任何未识别的序列当文本插入**（所以 hover 必须丢） |
| 启动脚本 | `C:\3rd_part\bin\pi`：`stty raw -echo`（原生进程改不了 termios）、`VTTY_STTY=<stty 路径>`、`PI_TUI_ESC_TIMEOUT=100` |

---

## 8. 调试手册

**开关**：`VTTY_DEBUG=1`（bridge 日志到 `%TEMP%\bridge-debug.log`）、`SPOOF_DEBUG=1`（spoof 日志到
`%TEMP%\spoof.log`）、`PTY` 相关变量见 README。

bridge 日志里能看到的行（现在只剩这些）：

| 行 | 含义 |
|---|---|
| `startup: discarded N stale input bytes` | 启动时丢掉的残留输入 |
| `size: CxR` / `size_setup: …` | pty 尺寸及初始值 |
| `stty size: unexpected output …` | 读尺寸失败（见第 9 节 P8），已有尺寸不变 |
| `injected … into pid N` / `child exited with N` | 注入结果、子进程退出码 |

spoof 日志里能看到的行（**输入侧的一切都看这里**）：

| 行 | 含义 |
|---|---|
| `input N bytes: … (state S)` | 过滤器收到的原始字节（前 40 条） |
| `deliver N bytes: …` | 真正送给应用的字节（前 40 条） |
| `dropped CSI reply` / `dropped OSC reply` / `dropped hover report` | 过滤决策 |
| `idle flush: N bytes` | 空闲冲刷（正常只在裸 ESC 时出现，N=1） |
| `emit WINDOW_BUFFER_SIZE_EVENT CxR` / `size watch: … -> wake` | resize 链路 |

**无 TUI 的回归**（最省时间，就 6 个用例）：

```sh
cd /d/git2/codebuddy/vtty && ./tools/probe-stdin.sh            # 默认测已部署的 bridge
./tools/probe-stdin.sh ./bridge.exe                            # 测刚编的
# 期望：只收到 1b(裸 ESC) + 1b[<0;9;9M(click) + 1b[A(arrow)，
#       spoof 那边看到 idle flush(1) / dropped OSC / dropped CSI / dropped hover
```

**真 pi 冒烟**（改动必须做）：起一个 test mintty 窗口跑 `pi`（不要加 `-m`，mintty 不认），
`VTTY_DEBUG=1 SPOOF_DEBUG=1` 后再看日志/界面。要验证：TUI 渲染、输入、粘贴、`/resume` 里 `Esc`/`Tab`/方向键、
鼠标点击与拖拽选择、拖窗口 resize、退出后光标恢复。具体做法见第 10 节。

**驱动一个测试窗口**（`tools/send.exe` / `tools/shot.exe`，2026-12-08 新增，实测可用）：

```sh
./tools/send.exe "#<mintty 的 pid>" text "hello"      # SendInput(KEYEVENTF_UNICODE)
./tools/send.exe "#<pid>" vk 1b                       # 裸 Esc；0d=Enter, 09=Tab, 41='A'
./tools/send.exe "#<pid>" ctrl 44                     # Ctrl+D（ctrl 43 = Ctrl+C）
./tools/send.exe "#<pid>" drag 100 200 600 265         # 拖拽选择
./tools/send.exe "#<pid>" hover 100 200 600 265        # 画圈触发 ?1003h hover 流
./tools/send.exe "#<pid>" resize 1000 620              # 拖窗口（测 resize）
./tools/shot.exe "#<pid>" /tmp/win.bmp                 # PrintWindow 截屏（被遮住也行）
```

要点：**窗口必须真的在前台**（send.exe 会 `AttachThreadInput` + `SetForegroundWindow`），
而且 **pty 必须已经 `stty raw -echo`**——否则 pty 行规会 echo 并在缓冲区里等 Enter，
现象就是"输入根本没到"（我为此白掉过半小时）。pi 会把窗口标题改成 `π - vtty`，
所以用 `#<pid>` 比用标题可靠。bash 会改写以 `/` 开头的参数，传斜杠命令要 `MSYS2_ARG_CONV_EXCL='*'`。

**查当前会话用的是哪个 bridge**：`Get-CimInstance Win32_Process -Filter "name='bridge.exe'"` 看
`CreationDate`，和部署文件 mtime 比 —— 旧进程不会被新部署替换，**必须重启 pi 才生效**。

---

## 9. 优化候选（按性价比）

| 优先级 | 事项 | 备注 |
|---|---|---|
| **P1 已完成**（2026-12-08） | 过滤搬进 `spoof.c`，`bridge` 退化为 injector（stdin/stdout 直接继承 mintty 的句柄，没管道、没字节泵） | 具体：bridge 删掉 `copy_thread`/`filter_*`，改为 `dup_inherit`+`STARTF_USESTDHANDLES` 交句柄；spoof 的 `reader_thread` 多了一段过滤状态机（逐字节，UTF-8 安全）+ 阻塞/轮询混合的超时。实测：probe-stdin 6 用例 OK，真 mintty 下打字/裸 ESC/中文 UTF-8/DA1+OSC 丢弃/hover 丢弃/点击拖拽/resize/退出全过 |
| P2 | "颜色可用 + 不泄漏"：只丢 DA1/DSR（`CSI …c`/`…R`），**放行 OSC**。DA1 被丢 → pi 的查询条目永不 shift → 后续 OSC 会被它吞掉，且 `onLateReply` 能拿到真实颜色 | 需先确认 pi 的 `onLateReply` 真会刷新主题（`queryTerminalColors` 调用点） |
| P3 | 输入合并：现在每个 UTF-16 单元一条 KEY_EVENT，libuv 每字节一次 `data` 事件（延迟/开销） | 观察 libuv 传给 `ReadConsoleInputW` 的 `len`，若为 1 则需要别的手段（如 spoof 攒一小段时间再交付） |
| P4 | 尺寸：让 spoof 自己 `fork stty`（或读 `TIOCGWINSZ`？原生进程不行），去掉 bridge 的 size 线程 | 只在 P1 之后才值得。注意 P8 |
| P5 | cooked 模式 echo 默认关闭（`g_echo` 初始 0） | TUI 用不到；但 `cat` 之类依赖控制台回显 → 需要权衡 |
| P6 | 清理 `winpty` 兜底路径与文档（pi 已不用 winpty；winpty 是 zellij 那边的 fallback） | 纯清理 |
| P7 | Ctrl+V 图片粘贴、IME、大块粘贴的边界 | spoof 的 clipboard/IME 路径未系统验证 |
| P8 | `stty size` 从原生父进程拉起来的 MSYS `stty` 大约一半概率直接崩（`stty.exe: *** fatal error` + `stty.exe.stackdump`，stackdump 在 bridge 的 CWD） | **不是这次改出来的**（管道版 bridge 一样，实测同样失败率）；目前靠 500 ms 重试。真要修：失败时同一轮内重试 2～3 次，或找不依赖 fork MSYS 运行时的读法 |
| P9 | 终端/窗口消失（mintty 被关）后，node 子进程不一定会退：`process.exit(0)` 后进程还在 | 旧架构（管道版）也一样；真要处理需要让 `reader_thread` 在 `ReadFile` 返回 0 时交付 EOF/关句柄（假控制台这边没实现 "stdin closed"） |

---

## 10. 回归清单（每次改动都跑一遍）

```sh
cd /d/git2/codebuddy/vtty && ./build.sh            # 编译
./tools/probe-stdin.sh ./bridge.exe                # 6 个输入用例（测刚编的）
# 部署（见第 2 节，rename + write）
./tools/probe-stdin.sh                             # 再测一次已部署的那份
```

**真 pty 回归**（没 TUI，但也走 mintty 的 pty，能盖住"句柄继承/尺寸/UTF-8/回复丢弃"）：

```sh
winlog=$(cygpath -w /tmp/ptyprobe.log)
mintty -t "VTTY TEST" -e bash -lc "cd /d/git2/codebuddy/vtty;
  export PROBE_LOG='$winlog' PROBE_SECONDS=120 SPOOF_DEBUG=1 VTTY_STTY=$(cygpath -w /usr/bin/stty.exe);
  stty raw -echo; ./bridge.exe 'C:\\node-win7\\node.exe' 'D:\\git2\\codebuddy\\vtty\\tools\\ptyprobe.js'" &
sleep 4
pid=$(powershell -NoProfile -Command "(Get-Process mintty | ? { \$_.MainWindowTitle -eq 'VTTY TEST' }).Id")
./tools/send.exe "#$pid" text "ab"; ./tools/send.exe "#$pid" vk 1b
./tools/send.exe "#$pid" resize 1000 620
cat /tmp/ptyprobe.log     # 应该有 data hex=61/62/1b，以及 RESIZE CxR
```

**真 pi 冒烟**：

```sh
/c/Git/usr/bin/mintty.exe -e /c/Git/usr/bin/bash.exe -lc "exec /c/3rd_part/bin/pi" &
pid=<上面那个 mintty 的 pid>
./tools/send.exe "#$pid" text "hello" && ./tools/shot.exe "#$pid" /tmp/pi.bmp   # 输入框里应有 hello
./tools/send.exe "#$pid" drag 100 200 600 265  && ./tools/shot.exe "#$pid" /tmp/pi2.bmp  # 有选区高亮
./tools/send.exe "#$pid" resize 1000 620       && ./tools/shot.exe "#$pid" /tmp/pi3.bmp  # 重新折行
./tools/send.exe "#$pid" ctrl 44               # 退出（慎：会真的让 pi 退出；不要用在用户的窗口）
```

界面检查：typing/paste 正常、`Esc` 能中断、`/resume` 里 `Esc` 取消 + `Tab` 切 scope、鼠标点击选择、
拖拽选择、拖窗口 resize、退出后光标/鼠标状态干净（没有 `[<35;…M` 残留）。

---

## 11. 铁律

1. **绝对不要 `taskkill /IM bridge.exe`** —— bridge 是当前 pi 的父进程，会直接把会话干掉（我干过一次）。
   只能按 PID，且先确认不是自己/用户正在用的会话。
2. **部署 exe 必须先 rename 再写**（运行中的镜像被锁），并留备份。
3. **源码是 CRLF**，用脚本改要按 CRLF 处理。
4. **md5 每次构建都不同**（PE 时间戳），判版本看 commit/源码。
5. **改过滤/状态机必须跑 `tools/probe-stdin.sh` + 真 pi 冒烟**；只看日志不算验证。
6. **别碰 pi 的 bundle**（`D:\npm-global\…\dist\bundle`）：那是编译产物，改动会被下次安装覆盖；
   真正的修法都在本仓库的 bridge/spoof 里。pi 的源码在 `/d/nodejs/pi`（只读参考）。
7. 文档/注释里的 `???` 结论都要有实测依据（本仓库的 README/docs 记录了几次"看起来对但实测错"的教训）。
8. **只对自己的测试窗口发键/发鼠标**：`tools/send.exe` 用 `#<pid>` 定位，先确认那个 pid 是你自己刚起的
   mintty（`Get-Process mintty | Select Id,MainWindowTitle,StartTime`）。往用户的 pi 窗口发 `ctrl 44` 等于替他退出。
9. 测试窗口里跑 bridge 前一定要 `stty raw -echo`，否则输入被 pty 行规吃掉/回显，看到的是假阴性。

---

## 12. 相关仓库

| 仓库 | 说明 |
|---|---|
| `revesis/vtty`（public，本仓库） | `spoof.c` / `bridge.c` / 探针工具 / 文档 |
| `revesis/zellij-win7`（private，`win7` 分支） | 同一套思路的 Rust 侧落地：`zellij-server/win/pty-helper/` 用真 pty 解决 Cygwin/MSYS pane；`zellij-client` 里的尺寸/原始字节/mintty 处理可互相对照 |
