# 从协议到代码：一套可复用的方法论

> 适用于 XMODEM / YMODEM、Modbus、TLV 自定义帧、文本协议（AT、JSON over UART）。
>
> 本文的 XMODEM 示例限定为：**128 字节数据块、Checksum/CRC 两种模式、阻塞式发送端**。不包含 XMODEM-1K、YMODEM 和所有厂商变体。

---

## 0. 先记住一句话

实现协议时，至少要分清两个视角：

- **格式**：一帧长什么样（字段、宽度、字节序、校验）→ 尽量写成可独立测试的编解码函数。
- **时序**：什么时候发、等什么、等多久、错了怎么办 → 需要保存会话状态，可以用显式状态机，也可以用与状态机等价的阻塞流程。

工程上通常拆成四块代码：

```text
┌──────────────────────────────┐
│ 应用层      文件 / Flash / 业务 │
├──────────────────────────────┤
│ 会话层      ACK/NAK/重传/取消   │  ← 时序与会话状态
├──────────────────────────────┤
│ 编解码层    pack()/unpack()     │  ← 格式
├──────────────────────────────┤
│ 收发层      read(timeout)/write │  ← 硬件与平台
└──────────────────────────────┘
```

一个实用的分层判据：**编解码层能不能脱离硬件单独测试**。能，通常就说明这部分职责分得比较清楚。

很多“写不出来”并不是因为协议本身难，而是因为把读串口、拼字节、推进业务、判断应答和错误恢复全揉进了一个函数。

---

## 1. 第零步：先锁定实现范围

在抄帧格式之前，先回答下面五个问题：

1. **协议版本/变体是什么**：原始 XMODEM、XMODEM/CRC，还是 XMODEM-1K？
2. **实现哪个角色**：发送方、接收方、客户端、服务器、主站还是从站？
3. **底层通道是什么**：UART、TCP、UDP、文件，是否保留消息边界？
4. **采用什么执行模型**：阻塞式、非阻塞事件驱动，还是 RTOS 任务？
5. **以哪份规范为准**：原始规范、行业规范，还是具体对端设备的兼容说明？

不要一开始就把所有变体混在一起。先完成一个小而完整的闭环，再扩展功能。

---

## 2. 第一步：把协议变成三张表和一张时序图

不要一上来写代码。先完成这些中间产物，它们就是把“文档语言”翻译成“代码语言”的桥梁。

### 表 A：帧格式表

XMODEM 128 字节数据块的公共部分：

| 偏移 | 字段 | 宽度 | 编码 | 说明 |
|---|---:|---:|---|---|
| 0 | SOH | 1 | 常量 `0x01` | 128 字节数据块；1K 的 STX 不在本文范围内 |
| 1 | blk | 1 | 二进制 | 从 1 开始，`0xFF` 后回绕到 `0x00` |
| 2 | `~blk` | 1 | 8 位反码 | 等于 `0xFF - blk` |
| 3 | data | 128 | 原始字节 | 最后一块不足时按所选规范填充，常见为 `0x1A` |
| 131 | check | 1 或 2 | 见下表 | 只对 128 字节 data 计算 |

两种校验模式不能混写：

| 变体 | 接收方启动字符 | 校验字段 | 完整数据块长度 |
|---|---|---|---:|
| 原始 XMODEM Checksum | NAK | 1 字节累加和，丢弃进位 | 132 字节 |
| XMODEM/CRC | ASCII `'C'` | 2 字节 CRC16，通常高字节先发 | 133 字节 |

本文所称 XMODEM CRC 指常见的 **CRC-16/XMODEM** 参数：多项式 `0x1021`、初值 `0x0000`、不反射、异或输出 `0x0000`。接入真实设备时仍应以对端规范为准。

任何帧格式表都必须回答：

1. 定长还是变长？长度字段在第几个字节、是否包含自身和帧头？
2. 校验算法和完整参数是什么？覆盖范围的起点和终点是什么？
3. 多字节字段的字节序是什么？不同字段是否可能不同？
4. 是否存在转义、COBS、SLIP 或帧界冲突？
5. 最大帧长和缓冲区上限是多少？

### 一张时序图：先画正常，再画异常

XMODEM 发送端的正常主线：

```text
接收方                         发送方
  | ---- 'C' 或 NAK 启动 ------> |
  | <------ Block N ------------ |
  | ---- ACK ------------------> |  发送方才推进块号和数据偏移
  | <------ Block N+1 ---------- |
  | ---- ACK ------------------> |
  |                             ... 数据全部确认后
  | <------ EOT ---------------- |
  | ---- ACK ------------------> |  此时才算完成
```

至少再补三张异常图：数据块损坏、ACK 丢失、EOT 应答丢失。**ACK 丢失尤其重要**：发送方会重发旧块，接收方必须识别重复块，不能重复写入 Flash。

### 表 B：会话状态转移表

状态表的列建议固定为：**当前状态｜事件｜条件｜动作｜下一状态**。不要只写“收到什么”，还要写清动作和状态去向。

| 当前状态 | 事件 | 条件 | 动作 | 下一状态 |
|---|---|---|---|---|
| `WAIT_START` | 收到 `'C'` | 支持 CRC | 初始化块号、偏移和 CRC 模式；组第 1 块并发送 | `WAIT_ACK` |
| `WAIT_START` | 收到 NAK | 支持 Checksum | 初始化块号、偏移和 Checksum 模式；组第 1 块并发送 | `WAIT_ACK` |
| `WAIT_ACK` | 收到 ACK | 仍有数据 | 推进偏移和块号；组建下一块并发送 | `WAIT_ACK` |
| `WAIT_ACK` | 收到 ACK | 数据已全部确认 | 发送 EOT | `WAIT_EOT_ACK` |
| `WAIT_ACK` | NAK、超时或约定的无效应答 | 未超重试上限 | **当前块内容、块号和偏移不变**，重发当前块 | `WAIT_ACK` |
| `WAIT_ACK` | 同上 | 超过重试上限 | 清理并报告失败 | `ERROR` |
| `WAIT_EOT_ACK` | 收到 ACK | — | 清理并报告成功 | `DONE` |
| `WAIT_EOT_ACK` | NAK 或超时 | 未超重试上限 | 重发 EOT | `WAIT_EOT_ACK` |
| 任意有效状态 | 收到约定的取消序列 | — | 按规范应答并退出 | `ERROR/CANCELLED` |

注意：**状态通常表示“正在等待什么”，不是所有动词都必须做成状态。** “发送当前块”可以是一个动作，真正持续等待的状态是 `WAIT_ACK`。

状态表中的一行不一定机械等于一个 `case`。具体代码可以按状态嵌套事件，也可以按事件分派状态，但每条逻辑都应能追溯到表中。

### 表 C：异常与恢复表

| 异常 | 检测位置 | 推荐处理 | 不能遗漏的点 |
|---|---|---|---|
| 校验错误 | 接收端编解码/会话层 | 按协议回 NAK 或丢弃 | 不同协议策略不同，不能一律回 NAK |
| ACK 丢失 | 发送端超时 | 重发当前未确认块 | 接收端可能收到重复块 |
| 重复的上一块 | 接收端序号检查 | 丢弃重复数据，再次 ACK | **不得重复写入 Flash** |
| 既非期望块也非重复块 | 接收端序号检查 | 按 XMODEM 规范终止或重新同步 | 不能悄悄当作正常块 |
| 等待应答超时 | 会话层定时器 | 有限次重试，超限失败 | 每次重试都应有上限 |
| 对端取消 | 会话层 | 按约定识别 CAN/CAN×2 并退出 | 取消序列存在实现差异 |
| 缓冲区不足 | 接收缓冲/应用层 | 背压、拒绝、NAK 或失败 | 不能无条件继续写入 |
| 持续断线 | 超时与重试计数 | 达到上限后退出并释放资源 | 重传不等于支持断点续传 |

超时和重试次数要标明是“协议规定”还是“本实现配置”，不要把某个实现的 1 秒、10 秒或 60 秒当成所有变体的统一常数。

---

## 3. 第二步：选择解析模型——一次性还是流式

| | 一次性解析（batch） | 流式解析（stream） |
|---|---|---|
| 输入 | 已经取得完整报文 | 任意大小的字节片段 |
| 解析状态 | 完整报文本身可以无状态 | 需要保存跨调用的解析进度 |
| 半包 | 调用方先收齐，或返回“数据不足” | 正确实现时可跨多次输入继续 |
| 连续多帧 | 根据帧长和返回消耗量循环解析 | 正确实现时可逐帧产出 |
| 常见场景 | 文件、单个 UDP 数据报、已缓存完整帧 | UART、TCP、事件式驱动 |

选择时主要看**通道是否保留消息边界、数据如何到达以及协议帧格式**，不能只看协议名字。

也要避免两个误解：

- “流式”本身不会自动处理粘包、半包和噪声；这些能力来自具体的帧同步、长度检查、缓冲、超时和错误恢复逻辑。
- UART 不一定必须逐字节解析。对于定长帧，也可以先积累到固定长度，再调用一次性 `unpack()`。

常见流式写法有两种：

1. **逐字节状态机**：内存可控，适合复杂帧界和增量处理。
2. **先攒够再解**：实现简单，适合 XMODEM 这种定长数据块。

无论选择哪一种，**字节级拆帧状态与会话级协议状态都是两回事**：前者回答“帧收齐了吗”，后者回答“现在该发下一块、重发旧块还是结束”。

---

## 4. 第三步：编解码层——组包和解包的通用规则

### 4.1 组包 `pack()`

下面示例使用固定宽度无符号整数，并明确规定多字节字段为小端，避免依赖主机字节序和浮点表示：

```c
#define MSG_WIRE_LEN 9u

static void put_le16(uint8_t **p, uint16_t v)
{
    **p = (uint8_t)(v & 0xFFu);
    ++(*p);
    **p = (uint8_t)(v >> 8);
    ++(*p);
}

static void put_le32(uint8_t **p, uint32_t v)
{
    **p = (uint8_t)(v & 0xFFu);
    ++(*p);
    **p = (uint8_t)((v >> 8) & 0xFFu);
    ++(*p);
    **p = (uint8_t)((v >> 16) & 0xFFu);
    ++(*p);
    **p = (uint8_t)(v >> 24);
    ++(*p);
}

static uint8_t xor8(const uint8_t *p, size_t n)
{
    uint8_t ck = 0;
    for (size_t i = 0; i < n; ++i) {
        ck ^= p[i];
    }
    return ck;
}

/* 返回帧长；负值表示参数或缓冲区错误。msg_t 字段均为固定宽度类型。 */
int msg_pack(uint8_t *out, size_t cap, const msg_t *m)
{
    if (out == NULL || m == NULL || cap < MSG_WIRE_LEN) {
        return -1;
    }

    uint8_t *p = out;
    *p++ = 0x55;
    *p++ = 0xAA;
    put_le16(&p, m->dev_id);
    put_le32(&p, m->voltage_uv);

    uint8_t ck = xor8(out, (size_t)(p - out));
    *p = ck;
    ++p;
    return (int)(p - out);
}
```

组包规则：

1. 用一个游标单向推进，字段宽度集中定义，减少散落魔法下标。
2. 多字节字段显式拆装，不依赖结构体内存布局和主机端序。
3. 长度和校验如果依赖已写内容，可以在最后计算或回填。
4. 如果传输 `float`，还需约定 IEEE 754 等表示和字节序；可先将其位模式复制到 `uint32_t`，再显式序列化。能使用定点整数时通常更简单。

### 4.2 解包 `unpack()`

```c
static uint16_t get_le16(const uint8_t **p)
{
    uint16_t v = (uint16_t)(*p)[0] |
                 (uint16_t)((*p)[1] << 8);
    *p += 2;
    return v;
}

static uint32_t get_le32(const uint8_t **p)
{
    uint32_t v = (uint32_t)(*p)[0] |
                 ((uint32_t)(*p)[1] << 8) |
                 ((uint32_t)(*p)[2] << 16) |
                 ((uint32_t)(*p)[3] << 24);
    *p += 4;
    return v;
}

/* >0：成功且返回消耗字节数；0：数据不足；<0：帧错误。 */
int msg_unpack(const uint8_t *b, size_t len, msg_t *m)
{
    if (b == NULL || m == NULL) {
        return -1;
    }
    if (len < MSG_WIRE_LEN) {
        return 0;
    }
    if (b[0] != 0x55 || b[1] != 0xAA) {
        return -2;
    }
    if (xor8(b, MSG_WIRE_LEN - 1u) != b[MSG_WIRE_LEN - 1u]) {
        return -3;
    }

    const uint8_t *p = b + 2;
    m->dev_id = get_le16(&p);
    m->voltage_uv = get_le32(&p);
    return MSG_WIRE_LEN;
}
```

解包规则：

1. **先验证长度，再访问对应字段**。
2. 返回值表示消费结果：`>0` 成功且为消耗字节数，`0` 数据不足，`<0` 错误。
3. 错误之后如何重新同步由调用方和协议共同决定，不能看到错误就盲目丢弃所有缓冲。
4. 编解码函数不直接操作硬件、不打印日志、不依赖可变的全局状态。

除了 `pack → unpack → memcmp` 回环测试，还要使用**独立计算的黄金报文**：否则编码和解码犯同一个错误时，回环仍可能通过。

---

## 5. 第四步：会话层——把“等待”和“重传”写成明确逻辑

### 5.1 会话上下文应该保存什么

以 XMODEM 发送端为例，至少需要：

- 当前状态；
- 当前块号和源数据偏移；
- CRC/Checksum 模式；
- 当前块的有效数据长度；
- 当前待确认帧及其线上长度；
- 当前帧是否已经组好；
- 重试计数和超时参数。

**收到 ACK 之前，不推进块号和偏移，并保留重发所需内容。**

### 5.2 修正后的 XMODEM 发送端骨架

下面代码重点展示状态关系。假设：

- `build_block()` 负责填充最后一块、计算 Checksum/CRC，并返回 132 或 133；
- `port_write_all()` 只有在全部写出后才返回 0；
- `port_read()` 返回实际字节数，0 表示超时，负值表示 I/O 错误；
- `file` 指向的数据在一次传输期间保持不变；
- 为突出主线，教学代码将单个 CAN 视为取消；需要 CAN×2 的对端应在此处替换为对应判断；
- NAK、超时和无效应答采用统一的有限重试策略，产品可按目标规范进一步细分。

```c
typedef enum {
    ST_WAIT_START,
    ST_SEND_BLOCK,
    ST_WAIT_ACK,
    ST_SEND_EOT,
    ST_WAIT_EOT_ACK,
    ST_DONE,
    ST_ERROR
} st_t;

#define XM_ACK  0x06
#define XM_NAK  0x15
#define XM_EOT  0x04
#define XM_CAN  0x18
#define XM_BLOCK_SIZE 128u
#define XM_MAX_RETRY   10u

int xmodem_send(port_t *p, const uint8_t *file, size_t len)
{
    if (p == NULL || (file == NULL && len != 0u)) {
        return -1;
    }

    st_t st = ST_WAIT_START;
    uint8_t blk = 1;
    uint8_t retry = 0;
    size_t off = 0;
    size_t valid_len = 0;
    size_t frame_len = 0;
    uint8_t frame[133];
    bool crc_mode = false;
    bool frame_valid = false;
    int result = -1;

    while (st != ST_DONE && st != ST_ERROR) {
        switch (st) {
        case ST_WAIT_START: {
            uint8_t c = 0;
            int r = port_read(p, &c, 1, 60000);
            if (r < 0) {
                result = -1;
                st = ST_ERROR;
            } else if (r == 0) {
                result = -2;                 /* 等待启动超时 */
                st = ST_ERROR;
            } else if (c == 'C' || c == XM_NAK) {
                crc_mode = (c == 'C');
                st = ST_SEND_BLOCK;
            } else if (c == XM_CAN) {
                result = -3;
                st = ST_ERROR;
            }
            break;
        }

        case ST_SEND_BLOCK:
            if (off >= len) {                /* 包括空输入：直接走 EOT */
                st = ST_SEND_EOT;
                break;
            }

            if (!frame_valid) {              /* 仅新块需要重组；重传复用旧帧 */
                valid_len = (len - off < XM_BLOCK_SIZE) ?
                            (len - off) : XM_BLOCK_SIZE;
                frame_len = build_block(frame, blk, file + off,
                                        valid_len, crc_mode);
                if (frame_len != (crc_mode ? 133u : 132u)) {
                    result = -4;
                    st = ST_ERROR;
                    break;
                }
                frame_valid = true;
            }

            if (port_write_all(p, frame, frame_len) != 0) {
                result = -5;
                st = ST_ERROR;
            } else {
                st = ST_WAIT_ACK;
            }
            break;

        case ST_WAIT_ACK: {
            uint8_t c = 0;
            int r = port_read(p, &c, 1, 1000);

            if (r == 1 && c == XM_ACK) {
                off += valid_len;            /* 最后一块使用实际有效长度 */
                ++blk;                       /* uint8_t 自然按 256 回绕 */
                retry = 0;
                frame_valid = false;
                st = (off >= len) ? ST_SEND_EOT : ST_SEND_BLOCK;
            } else if (r == 1 && c == XM_CAN) {
                result = -3;
                st = ST_ERROR;
            } else if (r < 0) {
                result = -1;
                st = ST_ERROR;
            } else if (++retry > XM_MAX_RETRY) {
                result = -6;
                st = ST_ERROR;
            } else {
                /* NAK、超时或无效应答：blk/off/frame 均不推进。 */
                st = ST_SEND_BLOCK;
            }
            break;
        }

        case ST_SEND_EOT: {
            uint8_t eot = XM_EOT;
            if (port_write_all(p, &eot, 1) != 0) {
                result = -5;
                st = ST_ERROR;
            } else {
                st = ST_WAIT_EOT_ACK;
            }
            break;
        }

        case ST_WAIT_EOT_ACK: {
            uint8_t c = 0;
            int r = port_read(p, &c, 1, 2000);

            if (r == 1 && c == XM_ACK) {
                st = ST_DONE;
            } else if (r == 1 && c == XM_CAN) {
                result = -3;
                st = ST_ERROR;
            } else if (r < 0) {
                result = -1;
                st = ST_ERROR;
            } else if (++retry > XM_MAX_RETRY) {
                result = -7;
                st = ST_ERROR;
            } else {
                st = ST_SEND_EOT;
            }
            break;
        }

        default:
            result = -8;
            st = ST_ERROR;
            break;
        }
    }

    return (st == ST_DONE) ? 0 : result;
}
```

这段骨架重点展示四件事：

1. 只有收到数据块 ACK，才执行 `off += valid_len`、`++blk`。
2. NAK 或超时重传时，`frame_valid` 保持为真，发送的是同一个待确认帧。
3. 最后一个数据块 ACK 后必须进入 `SEND_EOT → WAIT_EOT_ACK`，不能直接完成。
4. 空输入、末块不足 128 字节、重试超限和 I/O 错误都有明确去向。

它是教学骨架，不替代目标设备的完整兼容实现。真实产品还应按规范补充线路清理、取消序列、详细错误分类和日志。

状态继续增多时，可以改成表驱动，但表驱动并不会自动修复缺失的超时、事件或错误路径。

---

## 6. 第五步：收发层提供语义明确的原语

```c
int port_read(port_t *p, uint8_t *buf, size_t n, uint32_t timeout_ms);
int port_write(port_t *p, const uint8_t *buf, size_t n);
int port_write_all(port_t *p, const uint8_t *buf, size_t n);
void port_flush_input(port_t *p);
```

建议统一约定：

- `port_read()`：返回实际读到的字节数；0 表示超时；负值表示实际 I/O 错误。
- `port_write()`：返回实际写出的字节数或负错误码，允许部分写入。
- `port_write_all()`：循环处理部分写入；全部完成返回 0，失败返回负值。
- 超时单位统一为毫秒，错误与超时不能混为一谈。
- 中断里尽量只做必要搬运，例如写入环形队列；复杂解析放到任务上下文。
- `flush` 会丢弃数据，必须根据协议同步策略使用，不能把它当成普通错误处理的万能按钮。

“一次 `write()`”不等于线上原子发送，多次写也不天然错误。关键是协议双方的行为约定，以及发送端是否正确处理部分写入和底层错误。

ESP-IDF 中的典型对应关系：

```c
/* read  → */ int n = uart_read_bytes(UART_NUM_1, buf, want,
                                      pdMS_TO_TICKS(timeout_ms));
/* write → */ int n = uart_write_bytes(UART_NUM_1, buf, len);
/* flush → */ uart_flush_input(UART_NUM_1);
/* event → */ xQueueReceive(uart_queue, &ev, timeout);
```

使用时应继续检查当前 ESP-IDF 版本对返回值、阻塞、TX 缓冲和事件队列的具体约定。

---

## 7. 第六步：联调与测试——先证明每一层，再证明整体

推荐顺序：

1. **黄金报文测试**：用已知输入检查 `pack()` 的完整字节序列。
2. **PC 编解码单测**：正常、边界、错误长度、错误校验和随机回环。
3. **脚本化对端**：精确控制 ACK、NAK、延迟、丢包和重复包，而不是只靠人工点串口工具。
4. **虚拟串口联调**：com0com / socat，快速跑正常与异常流程。
5. **独立实现互通**：与 Tera Term、`sx/rx`、Modbus 工具等对接，避免两端共享同一个理解错误。
6. **真设备验证**：保留 hex 日志、状态迁移日志，必要时结合波形或逻辑分析仪。

XMODEM 发送端至少覆盖：

| 场景 | 验收标准 |
|---|---|
| 空输入、1 字节、127/128/129 字节 | 块数、末块填充和偏移正确，最终都有 EOT/ACK |
| 首次收到 `'C'` / NAK | 分别生成 133 / 132 字节帧，校验算法正确 |
| 中间收到 NAK | 重发同一块，块号和偏移不推进 |
| 模拟 ACK 丢失 | 超时重发同一块；接收端不会重复保存数据 |
| 连续错误超过上限 | 退出并释放资源，不无限重试 |
| EOT 应答丢失 | 重发 EOT，收到 ACK 后才成功 |
| 块号从 `0xFF` 回绕 | 下一块号为 `0x00`，不是 `0x01` |
| 持续断线或写失败 | 按错误策略退出，不宣称自动断点续传 |

推荐日志：

```text
[FSM] WAIT_ACK -> SEND_BLOCK (timeout, blk=2, retry=1)
[TX ] block=2, valid=128, wire=132
[RX ] NAK
[FSM] WAIT_ACK -> SEND_EOT (ack, blk=3, off=256)
```

---

## 8. 动手前问自己 12 个问题

1. 协议版本、变体和角色是什么？
2. 定长还是变长？长度字段多宽、是否包含自身？
3. 校验算法、完整参数和覆盖范围是什么？
4. 多字节字段的字节序和数值表示是什么？
5. 有没有特殊字节、转义或帧界冲突？
6. 最大帧长多少？缓冲区在哪里，溢出如何处理？
7. 谁先开口？启动和结束分别由谁发起？
8. 每个等待的超时是多少？超时与 I/O 错误如何区分？
9. 重试几次？重试时哪些变量绝不能推进？
10. 包号/事务 ID 如何回绕？重复包如何识别？
11. 半包、连续多帧和噪声由哪一层处理？
12. 正常结束、对端取消、持续断线分别如何退出并释放资源？

这些问题答完，代码结构通常就已经显现了。

---

## 9. 三个练习（按难度）

| 练习 | 练什么 | 验收 |
|---|---|---|
| 1. 给已有 XMODEM 接收端配发送端 | 状态机、重传、超时、EOT | 正常传输成功；丢 ACK 能重发旧块；EOT 确认后结束；持续故障能退出 |
| 2. 写 TLV 自定义协议的 `pack/unpack` | 编解码、长度回填、CRC、可移植字节序 | 黄金报文一致；边界和错误输入不越界；随机回环通过 |
| 3. 实现 Modbus RTU 主站读保持寄存器 | 事务、超时、异常码、帧间隔 | 能读真实从站；错站号按预期超时；异常响应不会被当成正常数据 |

练习的目标不是“抄出三个协议”，而是反复使用同一套过程：**锁定范围 → 填表画图 → 分层实现 → 故障注入**。

---

## 参考资料

- [XMODEM 原始规范](https://www.menie.org/georges/embedded/xmodem_specification.html) —— 原始帧格式、接收驱动、重传和 EOT/ACK 结束流程。
- [Georges Menie 的嵌入式 xmodem.c](https://www.menie.org/georges/embedded/xmodem.html) —— 同时包含接收和发送的参考实现；使用循环和 `goto`，不要误称为显式状态机示例。
- [FSC-0001：XMODEM/TeLink 数据链路章节](https://www.pcorner.com/list/BBS/FSC-0001.ZIP/INFO/) —— 提供发送方和接收方状态表，适合练习“状态表 → 代码”。
- [Berkeley Ptolemy：用 FSM 建模交替比特协议](https://ptolemy.berkeley.edu/ptolemyII/ptII8.1/ptII/ptolemy/domains/modal/demo/ABP/ABP.htm) —— 理解 ACK、序号、定时器和重复包如何构成可靠传输。
- [简易嵌入式自定义协议设计思路](https://www.eet-china.com/mp/a465826.html) —— 自定义帧、组包/解包与流式解析参考。

---

## 附录 A：半包、连续多帧、噪声

第 2 节表格里出现的三个词，描述的都是同一类现象：**本次 `read` 得到的字节数，和协议里的一帧对不上**。

先固定一帧样本（与 4.1 的 `msg_t` 对应，9 字节，小端）：

```text
偏移   0  1   2  3   4  5  6  7   8
      55 AA | 02 01 | 30 55 32 00 | AB
      帧头   dev_id   voltage_uv    校验
```

其中 `dev_id = 0x0102`，`voltage_uv = 0x00325530`，校验为前 8 字节逐字节异或（`0xAB`）。

### A.1 半包

一次 `read` 只返回 4 字节：

```text
55 AA 02 01
```

此时 `unpack` 必须返回 `0`（数据不足），**调用方保留这 4 字节**，等下一次 `read` 补上剩余 5 字节再解。

XMODEM 中对应“已收到 SOH，但 128 字节数据和校验还没到齐”。定长帧的另一种处理是先攒够固定长度再调用 `unpack`，效果等价。

### A.2 连续多帧

一次 `read` 返回 18 字节，两帧首尾相接：

```text
55 AA 02 01 30 55 32 00 AB | 55 AA 03 01 AA 55 32 00 B5
```

`unpack` 解出第一帧后返回 `9`（消耗字节数），调用方把读位置前移 9 字节，再解第二帧。

这正是 `unpack` 返回“消耗字节数”而非布尔值的原因：返回值同时承担了“这一帧有多长”的信息。

### A.3 噪声

字节流中混入不属于任何帧的字节，例如 `FF 00 13 55 AA ...`。此时 `b[0] != 0x55`，`unpack` 返回负值。

通行处理是**把起始位置前移一个字节重新找帧头**，而不是清空整个接收缓冲：被清空的部分里可能正好藏着下一帧的开头。

需要单独警惕的是**假帧头**：载荷中恰好出现 `0x55 0xAA`。因此帧头只能用于初步同步，最终判定必须依赖长度字段与校验字段。

### A.4 三者在调用方的统一处理

```c
size_t pos = 0;
while (pos + MSG_WIRE_LEN <= got) {
    int n = msg_unpack(buf + pos, got - pos, &m);
    if (n > 0) {
        pos += (size_t)n;                /* 成功：吃掉 n 字节 */
        handle(&m);
    } else if (n == 0) {
        break;                           /* 半包：保留剩余数据，等下次 read */
    } else {
        pos += 1;                        /* 噪声：滑一个字节重新同步 */
    }
}
```

三条分支正好对应三种现象。**不要**在 `n < 0` 时执行 `pos = 0` 或清空缓冲区，那会把后续有效帧一起丢掉。

---

## 附录 B：第 4 节逐行说明

### B.1 `pack()` 只做四件事

```c
uint8_t *p = out;                 /* 1. 游标从缓冲区头开始 */
*p++ = 0x55;                      /* 2. 写一字节，游标前移一字节 */
put_le16(&p, m->dev_id);          /* 3. 把一个多字节字段拆成多个字节写入 */
uint8_t ck = xor8(out, p - out);  /* 4. 对“已写出的字节”计算校验 */
```

`p - out` 是“已写出的字节数”，用它可以避免再维护一个整型下标，也不会出现下标与实际写入不同步的问题。

### B.2 `uint8_t **p` 的作用

C 语言参数按值传递，函数内修改形参不会影响调用方的变量。`put_le16` 需要让调用方的游标随写入前移，因此传入游标的地址 `&p`，在函数内通过 `*p` 修改它。

```c
**p = (uint8_t)(v & 0xFFu);   /* 解引用两次：*p 是游标，**p 是游标所指的字节 */
++(*p);                       /* 游标本身前移 */
```

### B.3 为什么不用 `memcpy(&out[2], &m->dev_id, 2)`

- `memcpy` 复制的是**内存中的表示**，其字节顺序由 CPU 和编译器决定，而不是协议规定。
- 协议约定的“小端”是**字节流上的约定**，两者不是一回事。
- 一旦对端字节序不同、字段宽度改变或结构体存在填充，`memcpy` 会静默产生错误结果，且难以定位。

同理，`float` 不宜直接按内存复制：应先约定 IEEE 754 等表示与字节序，更简单的做法是改用定点整数（示例中的 `voltage_uv` 即微伏整数）。

### B.4 `unpack()` 的三道检查

```c
if (len < MSG_WIRE_LEN) return 0;              /* ① 长度够不够 */
if (b[0] != 0x55 || b[1] != 0xAA) return -2;   /* ② 是不是帧头 */
if (xor8(b, 8) != b[8]) return -3;             /* ③ 校验对不对 */
```

**三道检查全部通过之前，不读取任何字段。** 顺序不能颠倒：长度检查必须最先，否则 `b[8]` 可能越界。

### B.5 `get_le16()` 中的端序

```c
uint16_t v = (uint16_t)(*p)[0] | (uint16_t)((*p)[1] << 8);
/*                    低字节                高字节左移 8 位 */
```

“先出现的字节是低字节，后出现的字节是高字节”，这就是小端的全部含义；大端只需把移位对象对调。

### B.6 手工演算一遍

以样本帧为例，跟踪 `msg_pack` 每一步的执行结果：

| 执行语句 | 缓冲区内容 | `p - out` |
|---|---|---:|
| `*p++ = 0x55;` | `55 __ __ __ __ __ __ __ __` | 1 |
| `*p++ = 0xAA;` | `55 AA __ __ __ __ __ __ __` | 2 |
| `put_le16(&p, 0x0102);` | `55 AA 02 01 __ __ __ __ __` | 4 |
| `put_le32(&p, 0x00325530);` | `55 AA 02 01 30 55 32 00 __` | 8 |
| `*p = ck;` | `55 AA 02 01 30 55 32 00 AB` | 9 |

把这张表手写一遍，“游标”“消耗字节数”“返回帧长”之间的关系就不需要再记了。
