# chtui

纯 C 的 TUI harness：curl 走模型 → 会话存档 → read/write/edit/shell 四个工具。
计划与全部实测记录见 [PLAN.md](PLAN.md)。

## 当前进度

**M7 完成**：沙箱路径判定 + `outside_policy` + `audit.jsonl` 审计。
七个里程碑都走完了，之后又在打磨：会话列表选择、第一句当标题、`/policy`。

```
make                      # 产出 ./chtui

./chtui --selftest        # digest.h 向量 + padding 边界 + jsmn/转义 + 响应解析用例
./chtui --hash <文件>     # 打印 "sha256 字节数"
./chtui --config          # 打印解析后的配置（首次会自动生成 config.json）
./chtui --ask "问题"       # 发请求（默认流式逐字出）
./chtui --replay <sse文件> # 离线回放录好的 SSE，不联网
./chtui                   # 直接开新对话（不带参数就行）
./chtui --chat            # 同上，显式写法
./chtui --resume <id|last|前缀>  # 接着上次聊
./chtui --sessions        # 列出所有会话
sh testdata/crosscheck.sh # 与 coreutils sha256sum 对拍 200 组 + 8MB
```

`config.json` 默认生成在二进制同目录，`api.key` 留空时读 `api.key_env` 指的
环境变量（默认 `CHTUI_API_KEY`）。本机测试用的 key 直接写进了 `config.json`，
`.gitignore` 里已排除。

## 依赖（都已实测，见 PLAN.md §一）

| 依赖 | 情况 |
|---|---|
| `vendor/jsmn.h` | 只分词，不解转义 → `src/json.c` 里补了 unescape / token 自动扩容 |
| `vendor/digest.h` | 0–8MB 全对，**≥512MiB 必错**（长度位在 32 位里算）→ `src/hash.c` 里加了硬上限拒绝 + 启动自检 |
| `curl` | 运行时 fork/exec，不链 libcurl |
| `ncursesw` | M5 才用上 |

## 目录

```
src/util.{c,h}   bstr、xmalloc、die
src/hash.{c,h}   digest.h 封装 + 自检 + 512MiB 上限
src/json.{c,h}   jsmn 封装（parse_auto / jo_get / ja_get / unescape）+ JSON 写
src/sse.{c,h}    SSE 事件切分（多行 data、忽略 id/event、[DONE]）
src/ui.h         界面 vtable（plain / curses 两套挂在同一个接口上）
src/ui_plain.c   plain 实现：推理段暗淡、正文直出、工具调用带 ⚙
src/ui_curses.c  curses 实现：状态栏 + 会话区 + 输入行
src/text.{c,h}   UTF-8 解码/宽度、按列折行（transcript）
src/sess.{c,h}   会话存档：建/追加/加载/查找，行号记账
src/tool.{c,h}   四个工具 + 守卫表 + 给模型的 schema
src/sec.{c,h}    shell 黑名单（沙箱在 M7）
src/main.c       命令 + 一次请求（流式/非流式自动判别）
testdata/        真机录的 SSE 样本、models.json、对拍脚本
```
## 会话存档

文件是 `<bindir>/sessions/<时间戳>-<4位hex>.jsonl`，**append-only**：

```json
{"t":"head","v":1,"id":"...","parent":null,"created":1796...,"model":"...","base":"...","sys_sha":""}
{"t":"msg","role":"user","content":"..."}
{"t":"msg","role":"assistant","content":"...","reasoning":"...","tool_calls":[...]}
{"t":"meta","usage":{"prompt_tokens":23,"completion_tokens":178,"total_tokens":201},"ms":3210}
```

- 一行一条，`reasoning` 只用来显示、**永远不写回请求体**（喂回去模型会开始自言自语）。
- `smsg.line` 记真行号，M6 的 regen 靠它截断。
- 加载遇坏行 → 报行号退出，不猜。**只有一种例外**：文件最后一行没有换行符
  （进程崩在半路），只打一行警告并丢掉，不阻止继续用。

`CHTUI_DUMP=1` 会把拼好的请求体整个打到 stderr，调上下文问题时用。

**空会话不落盘**：进去什么都不说直接退出（`/exit` 或 `^D`），不会留下一个空的 `.jsonl`。
文件是在写下第一条消息时才建的，head 行先攒在内存里。

## 工具

模型能调 `read` / `write` / `edit` / `shell`，调完结果作为 `role=tool` 入档、
再发一次请求，直到没有工具调用或到 `tools.max_rounds`（默认 25）。

**守卫**：`read` 时按 realpath 记下 `{sha256, size, mtime}`，`write`/`edit`
必须能对上这份记录才放行。所以：

- 没 read 过就想改已有文件 → 拒绝：「先 read 一遍」
- read 之后文件被外部改了 → 拒绝：「磁盘上的文件和上次 read 时不一样了（abc → def）」
- 守卫表是**进程内存**的，重启就没了 —— 这是保守设计，宁可多读一遍

`read` 的 `offset` / `limit` **按字符（码点）算，0 起**：

```
文件「第一行中文\n第二行\n」共 10 个字符
read path=… offset=3 limit=4  →  "中文\n第"     （第 3-6 个字符）
```

不按行也不按字节 —— 中文一字三字节，按字节切会劈开；按行切遇到超长单行就没法翻页。
返回尾巴会告诉你「共 N 字符 / M 字节，上面是第 X-Y 个字符，接着读用 offset=Y」。

`write` / `edit` 都是同目录 `mkstemp → write → fsync → rename`，断电不会写半个文件。
`edit` 的 `old_text` 必须在文件里恰好出现一次：0 次报没找到，多了要求给更多上下文。

`shell` 的超时是 `poll` + `SIGTERM`，2 秒还不死就 `SIGKILL`。
**前缀只在这里拼，永远不进上下文**。`deny_patterns` 是子串黑名单 ——
**这是限位不是沙箱**，`python -c "os.remove(...)"` 挡不住。

## 界面

有 tty 时自动进 curses 全屏；`CHTUI_PLAIN=1` 或非 tty 时退回到行模式（管道/脚本用）。
`CHTUI_MOUSE=1` 开鼠标报告（真·滚轮事件）；默认不开——Termux 的滑动本身就发 `↑↓`，
开了反而可能把触摸手势抢走。

| 键 | 作用 |
|---|---|
| `Enter` | 发送；如果输入还只是个前缀（比如 `/` 或 `/co`）则补全，不发送 |
| `Tab` | 补全选中的命令 |
| `/` | 弹命令菜单，继续打字会过滤，`↑↓` 选，`Esc` 关掉 |
| `↑` `↓` | **输入框空着时滚正文**（Termux 里滑动屏幕就是这两个键）；正在打字时翻历史 |
| `^P` `^N` | 翻输入历史（任何时候都好用） |
| `PgUp` `PgDn` | 滚一整屏 |
| `←` `→` `Home` `End` `^A` `^E` | 行内移动 |
| `^U` `^W` `^K` | 删整行 / 删一个词 / 删到行尾 |
| `^C` | 打断当前这一轮（正在跑的 curl 会被杀，这轮不入档）；提示符上是清空输入 |
| `^D` | 退出（等价 `/exit`） |

### 审批强度

`/policy` 看当前值，`/policy allow|ask|deny` 当场换：

```
! 当前审批强度：ask（allow / ask / deny）
! 沙箱外操作现在：deny
```

只改内存，重启回到 `config.json` 里的值。

`^C` 只置标记并杀子进程，让主流程正常收尾 —— 所以临时文件不会残留、没落盘的消息会回滚。
**连按两下 ^C** 才强杀（退出码 130）。

### 两个 ncurses 的坑（已修，记在这免得再踩）

1. **宽字符会把 ncurses 的屏幕记账搞歪**：连续重绘时会在行中间留下上一帧的残字。
   解法是每次重绘都 `clearok(stdscr, TRUE)` 强制整屏重画，不信它自己的模型。
2. **宽字符正好压在最后一列**时某些终端会折行。折行宽度取 `cols - 1`，留出最后一列。

### 已知简化

一行只记一种样式。如果上一段是推理、下一段是正文，恰好接在同一显示行里，
这一行会整行按后者的样式画。

## 上下文压缩 / 分叉 / 重发

```
/compact      手动压一次
/fork [N]     从第 N 条消息处开新会话（默认全部分叉）
/regen N      回到第 N 个提问之前，把它重新发一遍
```

压缩是**只追加事件、不删原文**：

```json
{"t":"compact","from":0,"to":4,"tokens_before":1234,"summary":"…"}
```

加载时 `[from, to)` 这段被一条摘要消息顶替，其余原样。好处是压缩可撤销、
`/regen` 能精确回到任何一点。多次压缩会合并成一条（新的 `from` 接旧的 `from`，
`to` 往后走），因为摘要永远覆盖「最早那段」。

**阈值**：`compact_at`（默认 0.6）× `ctx_limit`（默认 131072）。判断用的是**上一轮
实测的 `prompt_tokens`**，不是估算——比数数靠谱。触发后自动压，压完照常发请求。

**切点**：从末尾往前数，留够 `keep_recent_tokens`（默认 8000）的量，前面那段压掉。
如果整段都装得下，就只压最早那一条——否则「上下文超了」这个条件永远触发不了。

`/regen` 和 `/fork` 都会碰文件：

- `/regen` 先把整个文件备份成 `<id>.jsonl.bak-<时间戳>`，再原子重写。
- `/fork` 只拷 head 之外的行到某个消息边界，新 head 的 `parent` 指向原会话。
  留全部时会连 `compact` 事件一起带走。

### 一次 ASAN 抓出来的三个真 bug（都是这轮才暴露的）

1. **空字符串解转义后没有 NUL 结尾**。`json_unescape` 里 `n == 0` 时循环一次都不跑，
   缓冲区是 `malloc` 出来的未初始化内存，`jt_dup` 于是返回一个没有结尾的字符串。
   配置里 `system_file` 是空串时，`build_system` 就会拿它去 `fopen`，读出垃圾路径。
   平时内存刚好是零才没炸——ASAN 一上就现形。
2. **会话里 assistant 写在 user 前面**。M5 把用户消息改成「先不落盘、成功后再 commit」，
   结果 `sess_add(assistant)` 先写、`sess_commit()` 后写，文件里顺序反了。
   每轮单独看都正常（一问一答），跨轮看才发现。
3. **`make_summary` 里 `free(body)` 是二次释放**——`body` 已挂在 `msgs[1].content` 上，
   `msg_free` 已经 free 过。

现在整套自检也在 `-fsanitize=address,undefined` 下跑，干净。

## 沙箱与审计

```json
"security": {
  "sandbox_roots": ["/data/data/com.termux/files/home", "/storage/emulated/0/my_files"],
  "outside_policy": "ask",             // allow | ask | deny
  "audit": "audit.jsonl",              // 相对 bin 目录；空串 = 不记
  "audit_inside_roots": false,
  "deny_patterns": ["rm -rf /", "mkfs", "dd of=/dev/block", ":(){:|:&};:"]
}
```

- 判定 = `realpath()` 之后按**目录边界**前缀匹配（`/a/b` 不含 `/a/bc`）。根不存在就跳过。
- `read` / `write` / `edit` 的 `path` 参数逐个过判定；`shell` 只能做 `deny_patterns` 子串匹配。
- `outside_policy`：
  - `allow` 直接放行
  - `deny` 直接拒绝
  - `ask` 弹一行 `[y/N]`。**stdin 不是终端时一律拒绝** —— 管道模式下没有「人」，
    而且读一行会把后面排队的命令吃掉。
- 审计行：沙箱外的操作 + 被黑名单挡下的 shell。`audit_inside_roots: true` 时沙箱内也记。

```json
{"t":"tool","ts":1797006442,"name":"read","path":"/system/etc/hostname","inside":false,
 "ok":false,"guard":"denied","ms":73,"args":"{\"path\": \"/etc/hostname\"}"}
```

### 这个沙箱只管 read/write/edit，不管 shell

必须说清楚：**`shell` 工具能读写沙箱外的任何东西**。`cat /etc/shadow`、`curl` 上传文件、
`python -c "open('/x','w')"` 都拦不住 —— 前缀和黑名单是**限位不是沙箱**。
`deny_patterns` 只是挡住最明显的几条（`rm -rf /`、`mkfs`…），挡不住有心绕过。
真要隔离 shell，得靠操作系统层面的东西（单独用户、mount namespace、chroot），不是这层。

### `ask` 的表现

真机上长这样（pty 里实测过）：

```
! 要在沙箱外操作：/system/etc/hostname
允许这一次吗？  [y/N] y
```

按 `y` 放行并记审计，按别的键拒绝。纯管道模式下不会问，直接拒。

## 会话切换

`/sessions` 列出来（按修改时间倒序，`← 父id` 表示是分叉出来的）：

```
! /data/data/com.termux/files/home/chtui/sessions
  12-12 00:50  20261212-005011-e664  Qwen4-35B-A3B
  12-12 00:50  20261212-005003-02fe  Qwen4-35B-A3B
```

- `/resume` —— **弹列表选**（`↑↓` 移动，`Enter` 选，`Esc` 取消）
- `/resume <id|前缀|子串>` —— 直接指定
- `/new` —— 开一个新会话，屏幕清空
- `/del [id]` —— 删会话，**必须按 y 确认**；不带参数弹列表选

删掉当前正在用的那个也行，删完自动开一个新的：

```
! 删了 /…/sessions/20261212-010211-db6f.jsonl
当前已换成新会话 20261212-010214-9754
```

`.bak-*` 备份不跟着删（那是 `/regen` 留的救命稻草）。
非终端模式下确认一律返回「否」，所以管道里删不掉——要删自己 `rm`。

**会话的显示名 = 第一句用户输入**（超过 42 字节在字符边界截断加 `…`）：

```
  12-12 00:56  20261212-005601-4f45  第三段对话，用来测试标题
  12-12 00:56  20261212-005439-d134  帮我看看这个项目能不能编译
```

`/fork` 和 `/regen` 不带参数同样弹列表：

```
 重发哪一句？  (这之后的内容会被砍掉)
   1  帮我看看这个项目能不能编译
   2  第二个问题：Makefile 里有哪些目标
 Enter 选 · Esc 取消
```

`/fork` 列的是全部消息（带角色），选中的那条之后全砍掉。

非终端（管道/脚本）里 `ui_pick` 直接返回取消，会提示「也可以直接 /resume <id>」——
不会卡在等人按键上。

切换会把对方的历史重新铺一遍（用户消息、回答、工具结果都在）。
命令行那条 `--resume` 也还在，区别是不用重启进程。

## 三家协议

`api.provider` 决定用哪套格式，`api.url` 留空就按 provider 拼默认地址：

| provider | 默认地址 | 鉴权头 |
|---|---|---|
| `openai` | 必须自己填 | `Authorization: Bearer <key>` |
| `anthropic` | `https://api.anthropic.com/v1/messages` | `x-api-key` + `anthropic-version: 2023-06-01` |
| `gemini` | `…/v1beta/models/<model>:streamGenerateContent?alt=sse` | `x-goog-api-key` |

三家在协议上的差别，代码里是这样摊平的：

| | OpenAI | Anthropic | Gemini |
|---|---|---|---|
| 系统提示 | 一条 role=system 的消息 | 顶层 `system` 字段 | `systemInstruction` |
| 推理段 | `delta.reasoning_content` / `delta.reasoning` | `thinking_delta` | `parts[].text` + `thought:true` |
| 工具调用 | `tool_calls[].function.arguments` 是**转义过的字符串** | `tool_use` + `input_json_delta` 分片 | `functionCall.args` 整个对象 |
| 工具结果 | role=tool 的消息 | user 消息里的 `tool_result` 块 | `functionResponse` part |
| 结束标志 | `[DONE]` | `message_stop` | 连接关闭 |

内部的 **tool_calls 一律存成 OpenAI 形状**，所以同一个会话可以在三家之间来回切
（会话文件里的 tool_calls 不用改）。

⚠️ **诚实说明**：OpenAI 那条是拿 AMD 网关真机跑了几个月的。Anthropic 和 Gemini 的
请求体照官方文档拼的，流式/非流式解析用**手写样本**（`testdata/sse-anthropic-*.txt`、
`sse-gemini-*.txt`）验过 15 项，但**没有真 key 跑过**。第一次接真 key 时多半还要修
点边角（比如 Anthropic 对消息交替的要求有多严、Gemini 的 `thought` 字段实不实装）。

## 系统提示词（记忆文件）

```json
"prompt": {
  "system": "你是某某。",              // 内联，一般留空
  "system_dir": "mem",                // 这个目录下所有 *.md，按文件名排序拼进来
  "system_file": "",                  // 再加一个单独的文件
  "override": "",                     // 非空 → 上面全部作废，只用这个
  "override_file": ""                 // 非空且能读 → 连 override 也不管了
}
```

默认 `system_dir` 是 `mem`（相对二进制目录，也就是 `~/chtui/mem/`）。把记忆文件按
`00-xxx.md`、`01-yyy.md` 这样命名丢进去就按序加载：

```
mem/00-who.md    →  # 我是谁\n\n名字阿七。
mem/01-style.md  →  # 怎么说话\n\n先给结论。
```

拼出来是：

```
# 我是谁

名字阿七。

# 怎么说话

先给结论。
```

规则：
- 只读 `*.md`，按文件名排序，2MB 封顶
- 文件自己第一行是 `#` 标题就不再套 `## 文件名`；否则自动补一个
- 优先级 `override_file` > `override` > (`system` + `system_dir/*.md` + `system_file`)
- 相对路径都按二进制所在目录算

## 工具提示词（也能覆盖）

内置的四条工具说明写在 `tool.c` 里。想改又不想动源码：

```bash
./chtui --sysprompt > tools.json    # 导出当前的（含缩进，能直接改）
vim tools.json                      # 改 description
# config.json: "tools": { "schema_file": "tools.json" }
```

`schema_file` 是个 JSON 数组，认两种形状：OpenAI 的
`[{"type":"function","function":{...}}]`，或者裸的 `[{"name":...,"description":...,"parameters":...}]`。
参数 schema（`parameters`）会被原样搬到 Anthropic 的 `input_schema` 和 Gemini 的
`parameters` 上，所以一份文件三家通用。

设了 `schema_file` 之后 `--sysprompt` 打的是**覆盖后**的内容，方便来回迭代。

## Markdown

TUI 里正文按 markdown 渲染（`table` 也能画）。用的是「够用的子集」：

| 元素 | 渲染成 |
|---|---|
| `#` `##` `###` | 紫/蓝/绿 + 粗体，井号去掉 |
| `**粗**` `*斜*` `~~删~~` | `A_BOLD` / `A_ITALIC` / 暗色 |
| `` `行内代码` `` | 青色 |
| 代码块 | 青色 + 原样缩进（里面的 markdown 不当真） |
| ` ```markdown ` | **当正文解析**（模型爱把表格包在 markdown 围栏里） |
| `- ` / `1. ` | `•` / `1.` |
| `> ` | 左边 `│` + 暗色 |
| `---` | 一串 `─` |
| `[文字](url)` | 文字带下划线 + 暗色的 `(url)` |
| 表格 | 见下 |

表格按列宽对齐，表头加粗，超过屏幕宽度会按比例压窄并把长单元格截成 `…`：

```
工具  │ 作用                                    │ 关键约束
──────┼─────────────────────────────────────────┼──────────────────────────
read  │ 读取文本文件，返回内容 + 总字符数/字节… │ 超过读入上限会被拒绝；改文件前必须先 r…
write │ 整份覆盖写入文件                        │ 目标已存在时必须先 read 过且文件未被他…
```

列宽是**按渲染之后的宽度**量的：`**粗**`、`` `代码` ``、`[字](url)` 里的标记不占屏幕，
按原文本量会把列算宽，表头就比内容窄一截。

对齐由分隔行决定：`|:---|---:|` 就是左对齐和右对齐，`:` 两头都有是居中。

`--chat` / `--ask` 的**非 TUI 模式也画**（不带颜色，纯文本），所以管道和文件里也是对齐的表格。
行尾补白不会吐出去，右边可能看着有点毛边，但对齐是准的。

**做不到的**（终端的硬限制，不是没做）：字号大小、真正的公式排版（分式/根号/矩阵）、图片。
遇到 `$...$` 就原样显示，至少不失真。

已知取舍：
- 流式渲染是**按行**的——一行没收到换行符之前，那段先按纯文本显示
- 表格要等整块收完（遇到非表格行或 flush）才画，所以是「整块跳出来」而不是逐行长
- 改窗口宽度会重排普通段落，但**表格不会重画**（已经固化进逻辑行了）

## 踩过的坑（续）

- **`sess_commit` 在建文件之前就跑了**：第一条 user 是 `sess_add_soft` 进去的（`line=0`，文件还没建），
  然后 `sess_commit` 去写——`write_msg` 看见 `fd < 0` 直接静默跳过，接着 `sess_add(assistant)` 才建文件。
  结果就是**退出后首轮用户输入消失、模型回复还在**。修法：commit 里先 `sess_open_file()`，
  并且 `write_msg` 自己兜底（`fd<0` 就先建）。
- **`push_copy` 里 `k.line = s->fd >= 0 ? 0 : s->n + 1`**：这是「文件还没建」时代留下的假行号，
  文件改成懒创建之后它就变成了「这条消息永不落盘」。改成 `s->dir ? 0 : s->n + 1`——
  只有真的不落盘的纯内存会话（`--ask`）才给虚拟行号。
- **表格边框用 `COLOR_BLACK` + 默认背景**：黑底终端上等于没画。边框一律不指定颜色，只加 `A_DIM`，
  亮底暗底都看得见。
- **`mline_push(l, "  • ", 4, ...)`**：`•` 是 3 字节，长度写 4 会把 UTF-8 劈开。
  凡是手写中文/制表符常量的 push，长度一律 `strlen` 或 `sizeof-1`。
- **表格列宽按原始文本量**：`| **工具** |` 量出 8 列，实际只渲染 4 列，
  于是表头比内容窄、竖线错位。改成先 `inline_push` 解析再 `mline_width` 量，
  截断也改成对解析后的行做（`ml_cut`），顺带保留了截断处的样式。
- **``` ```markdown 围栏**：模型很爱把表格包在 `markdown` 围栏里，之前当普通代码块原样输出，
  看着像「markdown 没渲染」。现在围栏写了 `markdown`/`md` 就照常解析。
