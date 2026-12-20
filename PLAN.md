# chtui —— 纯 C + curses 的 TUI harness：评估 + 计划（v2，已实测线上接口）

> **进度**：M0 ✅（依赖层 + 构建 + 自检 + 200 组对拍）、M1 ✅（配置 + 非流式请求）、M2 ✅（SSE 流式 + plain 界面 + `--replay` 离线验收，实测首字节 0.51s 且逐步到达）、M3 ✅（会话 JSONL 存档 + `--chat`/`--resume`，实测跨进程续聊；坏行报行号，崩尾行宽容）、**M4 ✅（read/write/edit/shell + 哈希守卫 + 工具回灌，21 条确定性用例；实测模型自己走完「被拒→read→write」）、M5 ✅（curses 界面：中文宽度/折行/历史/编辑/resize/^C 优雅中断；pty 里逐项验过）、M6 ✅（压缩/分叉/重发；ASAN 跑出三个真 bug 并修掉）、**M7 ✅（沙箱路径判定 + ask/deny/allow + audit.jsonl；pty 里验过 ask 流程）**。
>
> **七个里程碑全部完成。**
>
> 之后的打磨：`/resume` `/fork` `/regen` `/del` 全部带 TUI 选择、会话用第一句当标题、
> `/policy` 切审批强度、**OpenAI / Anthropic / Gemini 三家协议**、系统提示词支持目录 + 覆盖。
>
> 结论先行：
> 1. **digest.h 可用但必须包一层**：0–8MB 全对，但 sha256 在 ≥512MiB 输入上长度位在 32 位里回绕，必错；无流式 API。
> 2. **jsmn 可用但只分词**：不解转义、不建父子链、不自动扩容，三件自己补。
> 3. **AMD Radeon 网关实测全通**：16 个模型，13 个支持 tools+streaming+reasoning；SSE 是标准格式但也有坑（见 §2.3）；**推理字段各模型叫法不同**；错误体不是 OpenAI 形状；**MiniCPM 系列 0.27–2.1s，比 DeepSeek 快一个数量级且 5 并发不排队**。
> 4. **curses 是对的**：ncursesw 6.5 已在 Termux，用 curses 而不是手撸 ANSI；TUI 抽成 `ui_ops` 接口，curses / plain 两套实现（非 tty 自动降级），将来 Windows 换 pdcurses 只改一个文件。

---

## 一、依赖实测（有据）

### 1.1 digest.h

| 项 | 结果 | 依据 |
|---|---|---|
| 自带向量 | PASS | `clang -O2 test.c && ./t` |
| 对拍 coreutils | 21 组长度全对（0,1,2,3,55,56,63,64,65,111,112,119,120,127,128,129,1000,4096,100000,8000000） | 自写 `fuzz.c` vs `sha256sum/sha512sum` |
| 含 `\0` 二进制 | 对 | `chk.c`，0..4096 步长 257 |
| 速度 | 8MB 双哈希 0.09s | `time` |
| **sha256 ≥512MiB** | **错** | `source_length*8` 在 `uint32_t` 里回绕：n=536870913 → 算出 bits=8（应 4294967304） |
| sha512/384 长度位 | 对（只写低 64 位，<2^61 安全） | 读码 |
| 内存模型 | 无 init/update/final，整块 malloc + memcpy | 读码 |
| typedef 块 | 必须 `#define SHA_TYPES_DEFINED` 先关；否则换 -std 就炸（C11 下重复同型 typedef 侥幸通过，实测） | `mix.c` |
| 二次包含 | `DIGEST_IMPLEMENTATION` 段无保护，只能一个 .c 定义 | 读码 |

**包装策略（`hash.c`）**：`SHA_TYPES_DEFINED` + 自己 include `<stdint.h>`；启动自检（"abc"/""/1KB 固定向量）不过就 fork `sha256sum` 兜底；read 工具限 4MiB，从根上避开 512MiB bug。

### 1.2 jsmn.h

- 只分词，字符串是原文切片，`\u00e9` 不还原（实测）→ 自写 `json_unescape()`（含 `\uXXXX` + 代理对）。
- 默认无父子链 → 开 `JSMN_PARENT_LINKS`；`JSMN_STRICT` 必开（否则 `:` 被当 primitive 终止符）。
- `JSMN_ERROR_NOMEM` → 自写 `json_parse_auto()` 翻倍重试。
- `pos` 是 `unsigned int`，>4GB 不支持（SSE 单条远小于此，无所谓）。
- `-std=c11 -Wall -Wextra` 零警告（实测）。单 .c 里 `JSMN_STATIC` 包含，省链接重名。

### 1.3 curl / 系统

- `curl 8.23.0 (aarch64-unknown-linux-android) OpenSSL/3.6.5`，支持 http/2、TLS。
- `ncursesw 6.5.20250830`：`curses.h`、`panel.h`、`libncursesw.so` 全在（`pkg-config --modversion ncurses` → 6.5）。
- `sha256sum/sha512sum`（coreutils）在 PATH，可做兜底。
- 当前 agent 会话 `tty` → **not a tty**，所以 plain 降级不是可选项。

---

## 二、AMD Radeon 网关实测（https://developer.amd.com.cn/radeon/api/v1）

### 2.1 模型清单（`GET /models`，16 个）

13 个 `tools:true streaming:true reasoning:true`：DeepSeek-V4.1-Flash、DeepSeek-V4-Flash、Gemma-4-31B-IT、GLM-5.3-Flash、Hy4-flash、Inkling-2-Mini、MiMo-V2.6-Flash、MiniCPM5-2B、MiniCPM-V-4.7-1B、MiniCPM-V-4.7-35B-A3B、Qwen3.8-27B、Qwen3.8-Flash-Next、Qwen4-35B-A3B。
3 个不可用（`tools:false, streaming:false`，`output:["decision"]`，`context_length:0`）：Clef、d3、d3-flash —— **别默认选它们**。

**实测对照（同一句 9.11 vs 9.9 + 一次 read 工具调用，各跑 2 遍）**

| 模型 | 简单问答 | 工具调用 | 推理字段 | context | 备注 |
|---|---|---|---|---|---|
| MiniCPM-V-4.7-1B | **0.27s** | 0.42s ✅ | 无 | 200k | 最快，答对数学 |
| MiniCPM5-2B | **0.57s** | 1.64s ✅ | `delta.reasoning` | 131k | 有推理段，最快带 reasoning 的 |
| MiniCPM-V-4.7-35B-A3B | 2.11s | 1.62s ✅ | 无 | 262k | 更能干，MoE 激活 3B，数学反而答错 |
| DeepSeek-V4-Flash | 3.5–14s | 14.4s ✅ | `delta.reasoning_content` | 1M | 慢，首 token 3.5–7.5s |
| Qwen3.8-Flash-Next | 4.2s | — | `delta.reasoning` | 262k | 容易把 token 全花在推理上 |

**默认用 MiniCPM5-2B**（快 + 带 reasoning，正好能验证推理渲染路径），重活 `/model` 切 35B 或 DeepSeek。MiniCPM 五个并发全 200、0.77–0.80s，不排队。

### 2.2 基本请求

`POST /chat/completions`，`Authorization: Bearer <key>`，OpenAI 兼容。实测：
- 非流式 3.5s，返回 `choices[0].message.content` + `usage`（额外带 `cost`、`metadata.routing` 等，忽略即可）。
- `system` role 生效（实测"你叫阿七" → 回复带"阿七"）。
- 未知参数（`seed`/`foo_bar`）**静默忽略**，不报错。
- 两个并发请求都 200，暂未见限流。
- 首 token 延迟 3.5–7.5s，之后按 token 流；TUI 必须有无聊等待动画。

### 2.3 SSE 格式（有坑，逐条记下）

```
data: {"id":"...","object":"chat.completion.chunk","choices":[{"index":0,"delta":{...},"finish_reason":null}]}
id: 0
                                    ← 空行分隔事件
...
data: {"...","choices":[],"usage":{...}}      ← include_usage 的 usage 块（choices 为空！）
event: done
data: [DONE]
id: 7
```

要点：
1. 每个事件除 `data:` 还有 `id:` 行，末尾还有 `event: done`。**只认 `data:` 行**，别的字段忽略；SSE 规范允许多行 `data:` 拼接，按规范做。
2. `choices` 可能是 `[]`（usage 块），`delta` 可能是 `null`/`{}` → 一律先判空再取值（实测踩到 `delta` 为 null 的 chunk）。
3. `reasoning_content` 键**恒存在但常为 `null`** → 判空要判 `null` 和空串，不能判键存在。
4. **推理字段各家叫法不同，三个名字**：
   - `DeepSeek-V4-Flash` → `delta.reasoning_content`（键恒存在，值常为 `null`）
   - `Qwen3.8-Flash-Next`、`MiniCPM5-2B` → `delta.reasoning`（非流式是 `message.reasoning`，`reasoning_content` 键根本不存）
   - `MiniCPM-V-4.7-*` → 完全没有
   → 解析器三个都试，谁非空取谁；判空要判 `null` **和**空串。
5. `tool_calls` delta 按 `index` 累积，`arguments` 是**逐片到达的 JSON 转义串**（实测片就是 `"{"`、`"\"path\""`、`"/etc"`、`"hostname"` 这种）。**必须累积原始切片、最后统一 unescape 一次**，不能一片一 unescape 再拼 —— 否则 `\u4e2d` 被切两半就废。
6. `max_tokens` 太小会被推理吃光：实测 Qwen `max_tokens:300` → `content:null`、`finish_reason:"length"`、`reasoning_tokens:103`。要专门给这个 case 提示用户，不能显示空回复。
7. **tool_calls 三个字段的分布实测**（MiniCPM 三款 + DeepSeek 一致）：`index` 每片都有；`id` **只在第一片**（`chatcmpl-tool-xxxx`），后续片是 `null`；`function.name` **只在第一片**，后续片为 `null`。→ 累积时只能「非空才写」，不能覆盖。终结信号是 `finish_reason:"tool_calls"`（三款 MiniCPM 实测都是）。
8. 工具结果回传（`role:"tool"` + `tool_call_id`）实测 DeepSeek 与 MiniCPM 全部正确消化，多轮连续两次工具调用（read → edit → 收尾）也通。

### 2.4 错误体不是 OpenAI 形状

| 场景 | 状态码 | 体 |
|---|---|---|
| 模型不存在 | 404 | `{"detail":{"error":{"message":"Model nope-nope is not available","type":"invalid_request_error","code":"model_not_found"}}}` |
| key 错 | 401 | `{"detail":"Invalid bearer token"}` |
| 正常 | 200 | 无 `error` 字段 |

→ `detail` 有时是字符串、有时是对象。错误提取顺序：`error.message` → `detail.error.message` → `detail`（字符串）→ 原始 body 前 512 字节。

---

## 三、R 已定的决策（v2 修订）

| 议题 | 决定 |
|---|---|
| 协议 | 先做 OpenAI `/chat/completions`（含 `tools`），端点用上表实测网关 |
| `/regen` | 只对**用户消息**regen，N = 第 N 个 user 消息 |
| edit | **也**加哈希守卫（与 write 同套） |
| shell 前缀 | 纯字符串前拼，无占位符 |
| 名字 | 目录 `~/chtui`，二进制 `chtui` |
| 上下文 | 加压缩机制：自动阈值触发 + 手动 `/compact` |
| 安全 | 简单审计 + 沙箱目录；指定目录内放行不审计，目录外走策略。**shell 不做特例**（不无条件记） |
| 路径 | 二进制/配置/会话/审计**全部同一个目录** `~/chtui/` |
| 默认模型 | `MiniCPM5-2B`（快 + 有 reasoning），重活 `/model` 切 |
| UI | 用 curses（ncursesw），抽接口以便换 pdcurses |

---

## 四、架构

```
chtui/
  Makefile                 -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -Wall -Wextra -O2 -lncursesw
  vendor/jsmn.h  vendor/digest.h     # 从 /storage 拷入（/storage 是 media_rw+noexec，不能当 include 根）
  src/util.{c,h}   dynbuf(bstr), xmalloc, path(realpath/join/mkdirs), time, json_escape/unescape
  src/json.{c,h}   jsmn 封装: parse_auto, tok_eq/tok_dup/find, jsonw_*（写不依赖 jsmn）
  src/hash.{c,h}   sha256 包装 + 启动自检 + sha256sum 兜底 + 哈希守卫表
  src/cfg.{c,h}    config.json 加载、默认值、`/proc/self/exe` 推二进制目录（非 Linux 用 argv[0] + PATH 搜索）
  src/http.{c,h}   curl fork/exec、行迭代、SSE 事件切分、错误体提取  ← 移植点：换 WinINet 只改这里
  src/api.{c,h}    message 模型、请求体构造、delta 累积（含 tool_calls 原始切片）、工具循环
  src/sess.{c,h}   JSONL 追加写/加载/compact/fork/regen
  src/tool.{c,h}   read/write/edit/shell + 守卫 + 审计
  src/ui.h         struct ui_ops 接口（init/fini/draw_input/print/status/progress/key/winsize）
  src/ui_curses.c  ncurses 实现（宽字符、SIGWINCH、行编辑、历史、流式追加）
  src/ui_plain.c   无 curses 降级（纯 stdout，行模式）
  src/main.c       selftest、参数、主循环、斜杠命令
```
约定：纯 C11、tab 缩进、无第三方运行依赖（除 curses + curl 二进制）。不用 `getline` 以外 POSIX 独占的东西；`fork/exec` 与 `pipe` 在 http.c 里隔离。

运行产物（全部同目录，`bindir = ~/chtui`，由 `/proc/self/exe` 推出）：
```
~/chtui/chtui           可执行
~/chtui/config.json     配置（首次运行没它就生成一份默认的）
~/chtui/sessions/*.jsonl 会话存档
~/chtui/audit.jsonl     审计（目录外操作）
```

### 4.1 curses 界面布局

```
┌ transcript（可滚动区，scrollok + wscrl） ────────────┐
│ 你 > ...                                            │
│ ⚙ read {"path":"/etc/hostname"}  → 12B              │
│ chtui > 内容……▌                                     │
│                                                     │
├ 状态行：model · ctx 12.3k/1M · ↑2.3k ↓456 · ¥0.0000 ┤
├ 输入行：> 光标在这里，行编辑 + 历史                  ┤
└─────────────────────────────────────────────────────┘
```
- 三个 `WINDOW*`：`w_body`（可滚）、`w_stat`（1 行）、`w_input`（1–4 行自适应）。
- 渲染节流：流式 token 到达不立刻重绘，累积到 30ms 或遇 `\n` 再 `wrefresh`；否则手机端刷屏。
- 中文：`setlocale(LC_ALL,"")` + 链接 `ncursesw` + 全程 `mvaddstr`（不用 `waddnwstr`，保 pdcurses 兼容）；宽度靠 `wcwidth` 算光标位置。
- `KEY_RESIZE` 重算布局；`timeout(30)` 让 `wgetch` 兼做动画/中断检测。
- Ctrl-C 在 raw 模式下不会发 SIGINT → 中间行显示 `[按 ^C 中断]`，检测到后 `kill(curl_pid)` 并丢弃本次回复（已收到的不入存档）。

## 五、会话档案（JSONL，append-only，崩不坏）

`<bindir>/sessions/<yyyymmdd-hhmmss>-<4位hex>.jsonl`：

```
{"t":"head","v":1,"id":"...","parent":null,"created":1796...,"model":"...","base":"<url>","sys_sha":"..."}
{"t":"msg","role":"user","content":"..."}
{"t":"msg","role":"assistant","content":"...","reasoning":"...","tool_calls":[...]}
{"t":"msg","role":"tool","tool_call_id":"...","content":"..."}
{"t":"tool","name":"write","args":"…","ok":true,"ms":3,"guard":"hash_ok"}     ← 审计
{"t":"compact","from":0,"to":17,"summary":"…","tokens_before":12000}          ← 压缩事件
{"t":"meta","usage":{...},"ms":1234}
```

**append-only 的关键好处**：压缩不删原文，只是追加一条 `compact` 事件；加载时依次应用 → 得到「live context」。这样 regen/fork 都能精确回到任意历史点，压缩也可撤销。

- **加载** = 逐行 jsmn 解析重建数组；坏行报行号退出，不猜。
- **compact**：`live = system + 最近至多 (from..to 的摘要) + to 之后的消息`；双阈值：字节估算 > `compact_at`（默认 60% 的 `context_length`，拿不到就按 120KB）自动提醒/自动压；`/compact` 手动。
- **fork**：新文件，把原文件行拷到某个**消息边界**（含该点之前的 compact 事件），head 里 `parent` 指向原 id。
- **regen N**：只针对第 N 个 **user** 消息。做法：扫行拿到该 user 消息的行偏移 → 备份 `<id>.jsonl.bak-<ts>` → 截断到该行之前 → 重新发送该内容。默认保留备份，`/regen!` 跳过备份。

## 六、工具语义（守卫 + 审计）

守卫表：`realpath → {sha256[32], size, mtime_ns}`，开放寻址 4096 槽。

| 工具 | 规则 |
|---|---|
| `read` | 读前后各 stat 一次，变了就报"读取期间被改"。**哈希永远算整个文件**，不是切片（否则守卫就废了）。默认只回前 `read_slice_bytes`（64KB ≈ 16k token），超了就明说「共 N 字符 / M 字节，上面是第 X-Y 个字符，接着读用 offset=Y」。**`offset`/`limit` 按字符（码点）计，0 起**——不按行，也不按字节，中文不会被劈开。单文件超 `read_max_bytes`（4MiB）直接拒绝 —— 那纯粹是 IO 闸门，防手滑读个视频进来。 |
| `write` | 目标存在 → 表里必须有且 hash 与磁盘现值一致，否则拒绝（提示"先 read"）。不存在 → 允许创建。写法 = 同目录 mkstemp → write → fsync → rename，原子。写后重算入库。 |
| `edit` | 同套守卫 + `old_text` 必须在文件中**恰好出现 1 次**（0 次报没找到，>1 次要求给更多上下文）。内部 = read + 替换 + 原子写。 |
| `shell` | `execv(shell_bin, {bin,"-c", prefix + cmd})`，**prefix 只在此拼，绝不进上下文**。stdout/stderr 合并，超 `max_output_bytes`（默认 32KB）截断标注。可配超时（poll + kill -TERM → 2s 后 -KILL）。 |

**安全审计（`security` 段）**
```json
"security": {
  "sandbox_roots": ["/storage/emulated/0/my_files", "/data/data/com.termux/files/home"],
  "outside_policy": "ask",          // allow | ask | deny，目录外行为
  "audit": "audit.jsonl",           // 相对 bin 目录；空串=不记
  "audit_inside_roots": false,      // 目录内默认不记（R 的要求）
  "deny_patterns": ["rm -rf /", "mkfs", "dd of=/dev/block", ":(){:|:&};:"]
}
```
- 路径判定 = `realpath()` 解析后按**目录边界**前缀匹配（`/a/bc` 不算在 `/a/b` 内），符号链接已解开；解析失败（文件不存在）先解析父目录。
- 逐个 **path 参数**过判定；`shell` 只能做静态 `deny_patterns` 子串匹配 —— **这是限位不是沙箱**，会在 README 里明说，不装作能拦。
- 审计行统一进 `~/chtui/audit.jsonl`（同一时间轴好回溯）：**目录内不记，目录外记；shell 不做特例，也按同一条规则走**（它本身不产生可判定的 path，所以不额外记）。

## 七、curl 调用

```
curl -sS -N --no-buffer --max-time <t> -X POST <url>
  -H "Content-Type: application/json" -H "Authorization: Bearer <key>"
  [-H <extra>...] --data-binary @<bindir>/sessions/.req-<pid>.json
```
- key 优先 config，其次 `getenv(key_env)`；空 key 启动即报错并提示怎么配。
- body 走临时文件（几十 KB 的参数塞 argv 会撞 ARG_MAX，也免引号地狱）；不 fork shell，直接 argv 数组。
- stdout 逐行读 → SSE 事件切分；stderr 单独收进临时文件，非 0 退出时把 stderr + `[http n]` 一起报。
- 服务端忽略 `stream:true` 返回整块 JSON → 检测首个非空 `data:` 是否是完整 completion 对象，走非流式分支，逻辑复用。
- `--replay <file>`：把录制好的 SSE 当 stdin 喂，完全离线跑通 UI 与解析（M2 验收就靠它，不用花 key）。

## 八、配置（`<bindir>/config.json`）

```json
{
  "api": {
    "url": "https://developer.amd.com.cn/radeon/api/v1/chat/completions",
    "model": "MiniCPM5-2B",
    "models": ["MiniCPM5-2B", "MiniCPM-V-4.7-35B-A3B", "DeepSeek-V4-Flash", "Qwen3.8-Flash-Next"],
    "key": "", "key_env": "CHTUI_API_KEY",
    "stream": true, "timeout": 300,
    "headers": [],
    "params": { "temperature": 0.7, "max_tokens": 4096 }
  },
  "prompt": { "system": "你是…", "system_file": "" },
  "shell": { "bin": "/data/data/com.termux/files/usr/bin/bash",
             "prefix": "", "timeout": 60, "max_output_bytes": 32768 },
  "tools": { "enabled": ["read","write","edit","shell"], "max_rounds": 25,
             "read_slice_bytes": 65536, "read_max_bytes": 4194304 },
  "context": { "compact_at": 0.6, "keep_recent_tokens": 8000, "summary_model": "" },
  "session": { "dir": "sessions" },
  "security": { "…": "见 §6" },
  "ui": { "show_reasoning": true, "throttle_ms": 30 }
}
```
- `params` 整个对象**原样**拼进请求体（jsmn 遍历再序列化），加新参数不改 C。
- `system_file` 内容拼在 `system` 后；文件不存在 = 启动报错，不静默忽略。
- 相对路径一律相对**二进制目录**（`/proc/self/exe` → `readlink`）。

## 九、里程碑（每步可跑可验）

| # | 内容 | 验收 |
|---|---|---|
| M0 | vendor 拷贝 + Makefile + `--selftest` | `./chtui --selftest`：sha256/512/384 向量 + jsmn 用例全 PASS，退 0；另跑 200 组随机大小与 `sha256sum` 对拍 |
| M1 | cfg + json + 一次非流式请求 | 用实测 key 真机跑通并打印回复；无网时 `--replay` 离线通过 |
| M2 | SSE 流式解析 + plain UI | `--replay testdata/sse-minicpm5-2b-reasoning.txt`（`delta.reasoning` 要命中）逐字流出；`sse-minicpm35b-toolcall.txt`（纯 content 无推理）正常；`sse-deepseek.txt`（`reasoning_content`）也认；`sse-qwen-reasoning.txt` 验证长推理段不卡不闪 |
| M3 | 会话 JSONL：写/加载/续聊 | 两次启动 `--resume` 后模型能引用上一轮；坏行报行号 |
| M4 | 四工具 + 守卫 | 用例：read→write 过；外部改文件后 write 拒；未 read 直接 write 拒；edit 多处匹配拒；`\u` 分片参数能拼对 |
| M5 | curses UI + 行编辑 + ^C 中断 | 交互手测；`stty` 前后干净；中文不裂；`KEY_RESIZE` 不崩 |
| M6 | compact / fork / regen N | compact 后仍能续聊；fork 文件 parent 正确；`/regen 2` 只重发第 2 条 user 且原文一字不差 |
| M7 | 安全审计 + 打磨 | 目录外 write 触发 ask/deny；审计行落在 JSONL；长会话不爆 context；`max_rounds` 拦住工具死循环 |

M0–M2 先打通"能验证的最小闭环"（`--selftest` + `--replay`），完全不依赖网络。
已录好的真机样本在 `testdata/`：MiniCPM 三款（含 toolcall 分片）、DeepSeek、Qwen、`models.json` 全量清单，以及 digest.h 的两个对比脚本 `fuzz.c`/`chk.c`。

## 十、风险 / 明说的短板

1. **`shell` 工具不是沙箱**。前缀 + 模式黑名单挡不住 `python -c "os.remove(...)"`。只能靠人看，事后追溯。
2. **curses 在手机上体验一般**：软键盘 + resize 频繁；`throttle_ms` 和 `KEY_RESIZE` 处理不好会闪。会留 `--plain` 强制降级。
3. **延迟取决于模型**：MiniCPM 系列 0.27–2.1s，DeepSeek 首 token 3.5–7.5s。等待动画仍要做（工具循环 + 压缩总结会累积）。
4. **推理模型吃 token**：Qwen 系列可能全花在 reasoning 上（实测 max_tokens=300 时 content 为空）。默认 `max_tokens` 4096 起。
5. **小模型能力有限**：MiniCPM-V-4.7-35B-A3B 在 9.11 vs 9.9 上答错，工具链还得多测。别拿它当推理真理，只当流程跑通工具。
6. **上下文 token 估算靠字节/4**，不准；`compact_at` 是保守触发，不是精确值。
7. **测试需要真 key**，key 明文放 config 里；建议程序支持从环境变量读、config 里留空。仓库里不落 key。

## 十一、开工前最后一件事

前面的都定了。剩下一个：**M0 现在就动，还是先看看你还有什么想加的？**
按计划我会先交 `~/chtui/` 的骨架 + `--selftest` + `--replay` 两个可跑不联网的东西，
让你先验依赖和解析层，再往上堆 curses 和会话。