# 交接说明：继续优化 bridge.exe / spoof.dll

写给下一个接手的人（另一个 pi 会话）。目标：让 pi（以及任意 TUI）在 **Windows 7 + mintty** 下跑得更好，
改动范围就是本仓库的 `bridge.c` 和 `spoof.c`。

先读这一页，再动手；第 11 节的铁律是踩过的坑，违反了会直接把用户正在用的 pi 会话弄断。

---

## 1. 为什么有这套东西

* Windows 7 **没有 ConPTY**（Windows 10 1809 才有）。
* mintty 给子进程**没有 Win32 控制台**（只有一个隐藏控制台，`GetConsoleMode` 都失败）。
* pi 的 `node.exe` 是**原生 Win32 程序**：只有 `GetFileType/GetConsoleMode/…` 说"这是控制台"，
  它才会进 TUI 模式（`process.stdout.isTTY === true`、`setRawMode` 可用）。

所以链路是：**管道 + 注入 `spoof.dll` 伪装控制台 + `bridge.exe` 中转**。

```
mintty (cygwin pty)
   │  stdin/stdout
   ▼
bridge.exe ── 建两条管道、CreateProcess(node, 挂起) ──► 注入 spoof.dll ──► Resume
   │  ←→ 双向搬字节；轮询 `stty size` 写共享映射
   ▼
node.exe (+ spoof.dll: fake file/console API、输入解码、尺寸事件)
```

`spoof.dll` 只 hook 子进程里**已加载模块**的 IAT（node.exe 自身），所以它只对"console 调用在
exe 自己的导入表里"的程序有效——Cygwin/MSYS 程序不满足（见 zellij 仓库的
`zellij-server/win/pty-helper/README` 说明），那是另一套方案。

---

## 2. 当前部署（`C:\3rd_part\bin\`）

| 文件 | 说明 | md5（2026-12-08 15:4x） |
|---|---|---|
| `bridge.exe` | 本仓库 `build.sh` 产物 | `89913ba1…` |
| `spoof.dll` | 同上（注入用） | `dd83e691…` |
| `pi` | 启动脚本：`stty raw -echo`、`VTTY_STTY`、`PI_TUI_ESC_TIMEOUT=100` | 1572 B |
| `bridge.exe.bak-*` / `spoof.dll.bak-*` | 历次回滚备份 | — |

**md5 不可用于判断版本**：PE 头里有构建时间戳，每次 `build.sh` 都会不同；要看源码/commit。

部署方式（**运行中的 exe 被锁，不能直接覆盖**）：

```sh
cd /tmp && python - <<'PY'
import os, time
data = open(r'D:\git2\codebuddy\vtty\bridge.exe','rb').read()
dst = r'C:\3rd_part\bin\bridge.exe'
if os.path.exists(dst):
    os.rename(dst, dst + '.bak-' + time.strftime('%H%M%S'))
open(dst,'wb').write(data); os.chmod(dst, 0o755)
PY
```

---

## 3. 构建

```sh
cd /d/git2/codebuddy/vtty && ./build.sh     # spoof.dll + bridge.exe + tools/key.exe
```

* MinGW-w64 gcc：`/c/mingw64/bin/gcc`（**不是** cygwin/msys 的 gcc）。
* 源码是 **CRLF**；用脚本改代码要先 `raw.replace('\r\n','\n')`，写回时再换回 CRLF，否则会整文件 diff。
* `bridge.c` ~560 行、`spoof.c` ~600 行，单文件、无依赖、改完 5 秒编译。

---

## 4. 代码地图：`bridge.c`

| 段 | 作用 |
|---|---|
| `dbg()` | 只在 `VTTY_DEBUG=1` 时写 `%TEMP%\bridge-debug.log`（**不要写 stderr**，stderr 就是终端） |
| `dll_next_to_me` / `inject` | 找 `spoof.dll`、`OpenProcess`+`VirtualAllocEx`+`CreateRemoteThread(LoadLibraryW)` |
| `find_stty` / `read_pty_size` | 用 `stty size` 读 pty 尺寸（原生进程只能**读** termios，不能写）；`VTTY_STTY` 覆盖 |
| `publish_size` | 写共享映射 `Local\vtty-size-<child pid>`（spoof 读它）+ 设 `COLUMNS/LINES` 环境（spoof 加载时读）+ 可选 `VTTY_SIZE_FILE` |
| `size_setup` / `size_thread` | 启动时定初值；每 500 ms 重新读 pty，变化时 `publish_size` |
| **`filter_replies` / `filter_flush`** | 输入过滤状态机（见第 5 节），全仓库最容易出 bug 的地方 |
| `copy_thread` | 输入方向：`PeekNamedPipe` 轮询（**不能用 `WaitForSingleObject`**，管道句柄即使没数据也报 signaled）→ `filter_replies` → 写子进程；空闲 ≥ `FILTER_IDLE_FLUSH_MS`(30) 调 `filter_flush`。输出方向：纯搬运 |
| `main` | 启动前写"关闭鼠标/焦点/括号粘贴上报"序列，并**丢弃 pty 里残留的输入**（上一个程序留下的，TUI 会把它当文本画出来）；然后建管道、挂起启动 node、注入、recover |

---

## 5. 输入过滤的现状（有意为之，别轻易放宽）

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
   编辑器里出现 `11;rgb:0000/0000/0000`。实测日志（bridge 的 `deliver` 行）就是这个顺序。
   → 丢掉回复让应用走 fallback（默认调色板），最稳。

---

## 6. 代码地图：`spoof.c`

| 段 | 作用 |
|---|---|
| `patch_all` / `patch_module` | 遍历已加载模块，按导入名替换 IAT 槽位。hook 名单：`GetFileType` `GetConsoleMode` `SetConsoleMode` `GetConsoleScreenBufferInfo` `GetConsoleCursorInfo` `SetConsoleCursorInfo` `GetNumberOfConsoleInputEvents` `WriteConsoleW/A` `ReadConsoleW/A` `ReadConsoleInputW` `WriteConsoleInputW` `CreateFileW/A`(CONIN$/CONOUT$) `DuplicateHandle` `CloseHandle` `RegisterWaitForSingleObject` |
| `is_ours` / `remember` / `forget` | 只对"我们的"句柄做伪装（std handles、`CONIN$` 复制品、`DuplicateHandle` 出来的副本） |
| `g_cooked` / `g_echo` / `g_consumer` | 模拟控制台的 canonical/echo 状态（TUI 会自己关掉；`ReadConsoleW/A` 走 cooked 路径时才会 echo） |
| `in_start` / `reader_thread` / `in_decode` | 一个线程读 stdin 管道，UTF-8 解码进 `g_inbuf`，用 `g_data_event`/`g_in_event` 唤醒消费者 |
| `fake_read_input_w` / `fake_peek_input` | **一个 UTF-16 单元一条 KEY_EVENT**（libuv 需要）；尺寸变化时插 `WINDOW_BUFFER_SIZE_EVENT` |
| `fake_register_wait` | libuv 在"控制台"句柄上 `RegisterWaitForSingleObject`，改成等我们的 event |
| `size_attach` / `size_watch_thread` | 打开 bridge 建的共享映射 `Local\vtty-size-<pid>`，供 `fake_sbi` 报告尺寸 + 变更时发 resize 事件 |
| `fake_write_w/a` | 写回管道前把 UTF-16 转 UTF-8（保持 UTF-8 字节流） |
| `DllMain` | 解析真实 API 指针 → `patch_all()` |

已知局限（优化候选，见第 9 节）：输入是**逐字节 KEY_EVENT**（libuv 每字节一次 `data` 事件）；
cooked 模式的 echo 仍默认开启；只 patch 加载时刻已存在的模块。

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

bridge 日志里能看到的行：

| 行 | 含义 |
|---|---|
| `startup: discarded N stale input bytes` | 启动时丢掉的残留输入 |
| `size: CxR` / `resize …` | pty 尺寸及变化 |
| `input N bytes: … (state S)` | 过滤器收到的原始字节（前 40 条） |
| `deliver N bytes: …` | 真正送给子进程的字节（前 40 条） |
| `dropped CSI reply` / `dropped OSC reply` / `dropped hover report` | 过滤决策 |
| `idle flush: N bytes` | 空闲冲刷（正常只在裸 ESC 时出现，N=1） |

**无 TUI 的回归**（最省时间，就 6 个用例）：

```sh
cd /d/git2/codebuddy/vtty && ./tools/probe-stdin.sh
# 期望：只收到 1b(裸 ESC) + 1b[<0;9;9M(click) + 1b[A(arrow)
```

**真 pi 冒烟**（改动必须做）：起一个 test mintty 窗口跑 `pi`（不要加 `-m`，mintty 不认），
`VTTY_DEBUG=1` 后再看日志/界面。要验证：TUI 渲染、输入、粘贴、`/resume` 里 `Esc`/`Tab`/方向键、
鼠标点击与拖拽选择、拖窗口 resize、退出后光标恢复。

**实测鼠标/键盘**：`SendInput`/`SendKeys` 到 mintty 常常送不到（别浪费时间，我试过多次）：
* 触发 hover：`SetCursorPos` 在窗口内画圈（先生成 `?1003h`）；
* 点击：`mouse_event(0x0002/0x0004)`。

**查当前会话用的是哪个 bridge**：`Get-CimInstance Win32_Process -Filter "name='bridge.exe'"` 看
`CreationDate`，和部署文件 mtime 比 —— 旧进程不会被新部署替换，**必须重启 pi 才生效**。

---

## 9. 优化候选（按性价比）

| 优先级 | 事项 | 备注 |
|---|---|---|
| P1 | 把过滤逻辑搬进 `spoof.c`，`bridge` 退化为"起进程+注入+尺寸轮询"的 injector（stdin/stdout 直接继承 mintty 的句柄，不要管道和字节泵） | 少一层中转、少一处状态机；spoof 本来就是逐字节解码器，天然有超时。工作量：spoof +100 行、bridge 减到 ~120 行，需完整回归 |
| P2 | "颜色可用 + 不泄漏"：只丢 DA1/DSR（`CSI …c`/`…R`），**放行 OSC**。DA1 被丢 → pi 的查询条目永不 shift → 后续 OSC 会被它吞掉，且 `onLateReply` 能拿到真实颜色 | 需先确认 pi 的 `onLateReply` 真会刷新主题（`queryTerminalColors` 调用点） |
| P3 | 输入合并：现在每个 UTF-16 单元一条 KEY_EVENT，libuv 每字节一次 `data` 事件（延迟/开销） | 观察 libuv 传给 `ReadConsoleInputW` 的 `len`，若为 1 则需要别的手段（如 spoof 攒一小段时间再交付） |
| P4 | 尺寸：让 spoof 自己 `fork stty`（或读 `TIOCGWINSZ`？原生进程不行），去掉 bridge 的 size 线程 | 只在 P1 之后才值得 |
| P5 | cooked 模式 echo 默认关闭（`g_echo` 初始 0） | TUI 用不到；但 `cat` 之类依赖控制台回显 → 需要权衡 |
| P6 | 清理 `winpty` 兜底路径与文档（pi 已不用 winpty；winpty 是 zellij 那边的 fallback） | 纯清理 |
| P7 | Ctrl+V 图片粘贴、IME、大块粘贴的边界 | spoof 的 clipboard/IME 路径未系统验证 |

---

## 10. 回归清单（每次改动都跑一遍）

```sh
cd /d/git2/codebuddy/vtty && ./build.sh            # 编译
./tools/probe-stdin.sh                             # 6 个输入用例
# 部署（见第 2 节，rename + write）
# 起 testmintty 跑 pi：
/c/Git/usr/bin/mintty.exe -e /c/Git/usr/bin/bash.exe -lc "exec /c/3rd_part/bin/pi"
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

---

## 12. 相关仓库

| 仓库 | 说明 |
|---|---|
| `revesis/vtty`（public，本仓库） | `spoof.c` / `bridge.c` / 探针工具 / 文档 |
| `revesis/zellij-win7`（private，`win7` 分支） | 同一套思路的 Rust 侧落地：`zellij-server/win/pty-helper/` 用真 pty 解决 Cygwin/MSYS pane；`zellij-client` 里的尺寸/原始字节/mintty 处理可互相对照 |
