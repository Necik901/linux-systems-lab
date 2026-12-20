# linux-systems-lab

[![CI](https://github.com/Necik901/linux-systems-lab/actions/workflows/ci.yml/badge.svg)](https://github.com/Necik901/linux-systems-lab/actions/workflows/ci.yml)

两个 Linux 系统编程的最小可运行实验，全部用 C 写成，零第三方依赖：

| 目录 | 内容 | 验证方式 |
| --- | --- | --- |
| [`char-driver/`](char-driver/) | 字符设备驱动 `chardev_demo`：`open/read/write/ioctl`、设备节点自动创建、带错误回滚的 `init/exit` | 编译 → `insmod` → 用户态测试程序（39 项检查）→ `rmmod` |
| [`epoll-echo/`](epoll-echo/) | 单线程、边沿触发（`EPOLLET`）的 TCP 回显服务器，带每连接输出缓冲和背压 | 编译 → 启动 → Python 集成测试（小包、逐字节、半关闭、1 MiB 大包、32 并发客户端） |

CI（GitHub Actions，`ubuntu-latest`）每次推送都会在真实 Linux 内核上完成：编译模块、`insmod` 加载、跑完所有读写/ioctl 检查、`rmmod` 卸载，再编译并压测 epoll 服务器。上面的徽章即最近一次结果。

## 目录结构

```
linux-systems-lab/
├── .github/workflows/ci.yml        # 编译 + 内核内加载测试 + 回显服务器集成测试
├── README.md
├── LICENSE
├── char-driver/
│   ├── Kbuild                      # obj-m += chardev_demo.o
│   ├── Makefile                    # module / tests/test_chardev / test / clean
│   ├── chardev_uapi.h              # 内核与用户态共享的 ioctl 定义
│   ├── chardev_demo.c              # 驱动本体
│   ├── test.sh                     # insmod → 等设备节点 → 测试 → rmmod（trap 兜底）
│   └── tests/test_chardev.c        # 用户态测试程序
└── epoll-echo/
    ├── Makefile                    # echo_server / test / clean
    ├── echo_server.c               # 服务器本体
    └── tests/test_echo.py          # 集成测试（仅标准库）
```

## 环境要求

- Linux，root 权限（仅驱动部分需要；epoll 服务器不需要）
- `gcc` / `make`、与当前内核匹配的头文件（Ubuntu/Debian：`sudo apt install build-essential linux-headers-$(uname -r)`）
- `python3`（只用于 epoll 服务器的测试脚本）

在 Ubuntu 22.04 / 24.04 上验证通过（见 CI 日志）。内核 5.x ~ 6.x 均可编译，`class_create()` 在 6.4 前后的签名差异已用 `LINUX_VERSION_CODE` 做了条件编译。

---

## 1. 字符设备驱动 `char-driver`

### 编译

```bash
cd char-driver
make                 # 产出 chardev_demo.ko 与 tests/test_chardev
```

若内核头文件不在默认位置，可显式指定：`make KDIR=/lib/modules/$(uname -r)/build`。

### 加载与设备节点创建

```bash
sudo insmod chardev_demo.ko
```

驱动走的是标准的三件套：`alloc_chrdev_region()` 申请设备号 → `cdev_add()` 注册 `file_operations` → `class_create()` + `device_create()` 在 `/sys/class/chardev_demo/` 下发通知，由 **udev（或 devtmpfs）自动创建 `/dev/chardev_demo`**，通常几百毫秒内出现。

没有 udev 的环境（精简容器、initramfs）需要手动创建节点，主设备号从 `/proc/devices` 取：

```bash
MAJOR=$(awk '$2=="chardev_demo"{print $1}' /proc/devices)
sudo mknod /dev/chardev_demo c "$MAJOR" 0
```

`test.sh` 已经包含了这个回退逻辑：先等 udev 最多 5 秒，节点仍不存在就自动 `mknod`。

### 一键测试（加载 → 测试 → 卸载）

```bash
sudo ./test.sh        # 或 make test
```

脚本用 `trap ... EXIT` 保证无论测试成败都会 `rmmod`，结束时打印 dmesg 和 `RESULT: PASS/FAIL`。

### 手动分步操作

```bash
sudo insmod chardev_demo.ko
ls -l /dev/chardev_demo
./tests/test_chardev /dev/chardev_demo      # 39 项检查，退出码 0 即全部通过
sudo rmmod chardev_demo
dmesg | tail -n 5                           # 应看到 loaded / unloaded 两行
```

也可以只用 shell 做一次最直观的验证：

```bash
printf 'abc' | sudo tee /dev/chardev_demo >/dev/null
sudo cat /dev/chardev_demo                   # 输出 abc
```

### 驱动行为说明

- **共享缓冲**：一个 4096 字节的内核缓冲（`kzalloc` 分配，初始全零）。所有打开的文件描述符看到的是同一份数据，但每个文件描述符有各自独立的读写位置。
- **read**：从当前位置拷贝到用户态；到末尾返回 0。拷贝失败返回 `-EFAULT`。
- **lseek**：由 `chardev_llseek()` 实现 `SEEK_SET`/`SEEK_CUR`/`SEEK_END`，其中 `SEEK_END` 以当前有效长度为准，结果小于 0 返回 `-EINVAL`。（字符设备不设置 `.llseek` 时内核默认是 `no_llseek`，会返回 `ESPIPE`；而 `default_llseek` 按 inode 的 `i_size` 计算，字符设备上恒为 0，满足不了“文件末尾 = 数据末尾”的语义。）
- **write**：从当前位置写入；写满容量时做**短写**（返回实际写入的字节数），位置已经在容量末尾还继续写则返回 `-ENOSPC`。写入超过当前长度的位置时，中间的空洞保持为零。
- **互斥**：缓冲区、长度和统计计数由一把 `mutex` 保护；`read/write` 用 `mutex_lock_interruptible`，可被信号打断。

### ioctl 一览

| 命令 | 方向 | 参数 | 作用 |
| --- | --- | --- | --- |
| `CHARDEV_IOC_GET_LEN` | 内核 → 用户 | `__u32 *` | 返回缓冲区中有效字节数 |
| `CHARDEV_IOC_RESET` | 无参数 | — | 缓冲区清零，长度置 0 |
| `CHARDEV_IOC_GET_STATS` | 内核 → 用户 | `struct chardev_stats *` | 返回打开数/调用次数/读写字节数/缓冲长度等快照 |

未知命令返回 `-ENOTTY`。

### 错误处理与清理

`init` 中每一步失败都按相反顺序回退，不会留下半初始化的状态：

```
alloc_chrdev_region 失败 → 释放缓冲
class_create 失败        → cdev_del → unregister_chrdev_region → 释放缓冲
device_create 失败       → class_destroy → cdev_del → unregister_chrdev_region → 释放缓冲
```

`exit` 对称地拆除所有资源。`test_chardev` 的 39 项检查覆盖：复位、写入/长度/回读/EOF、覆盖写不改长度、追加写、统计计数、写满截断与 `ENOSPC`、复位清零、未知 ioctl 返回 `ENOTTY`、第二个文件描述符看到共享缓冲且 `open_count` 正确增减。

### 已知边界（刻意保留的最小实现）

- 单一设备实例，不支持 `poll`/`mmap`，不处理 32 位兼容进程的 `compat_ioctl`。
- 卸载前必须确保没有进程占用设备（未注册模块引用计数保护之外的强制回收）。
- 不支持并发写同一位置的原子性保证——互斥只保证单次系统调用内部一致。

---

## 2. epoll 回显服务器 `epoll-echo`

### 编译与运行

```bash
cd epoll-echo
make                       # 产出 echo_server
./echo_server              # 默认监听 0.0.0.0:9000
./echo_server 19000        # 或指定端口
```

### 测试

```bash
make test                  # 启动服务器 → 跑 Python 集成测试 → 停止服务器
```

等价的手动步骤：

```bash
./echo_server 19000 &
python3 tests/test_echo.py 127.0.0.1 19000
kill %1
```

最快的冒烟验证（另开一个终端）：

```bash
printf 'hello\n' | nc 127.0.0.1 9000
```

集成测试覆盖五组场景：

1. 单连接小消息回显；
2. 逐字节发送 15 字节，验证顺序与完整性；
3. 半关闭：发送 32 KiB 后 `shutdown(SHUT_WR)`，应收到完整回显后看到 EOF；
4. 1 MiB 大包（由读线程并发接收），验证输出缓冲写满后的背压与恢复；
5. 32 个并发客户端各发 50 条 1 B–8 KiB 随机消息，逐条校验回显顺序。

### 设计要点

- **边沿触发**：所有 socket 以 `EPOLLIN | EPOLLET` 注册（监听 socket 也一样），读写都必须循环到 `EAGAIN` 为止。`accept4()` 直接带 `SOCK_NONBLOCK | SOCK_CLOEXEC`。
- **每连接输出缓冲**：64 KiB。读到的新数据直接放在缓冲尾（`out + out_len`），从头部（`out_sent`）开始用非阻塞 `write()` 发送。发送部分完成时通过 `memmove` 把未发送部分搬到开头，避免环形缓冲的边界判断，代价是一次内存拷贝——数据量小，换可读性。
- **背压**：缓冲真正的满且未发送时，不再读取该连接，而是把事件掩码临时改成只监听 `EPOLLOUT`，让内核接收缓冲去反压对端；缓冲排空后 `epoll_ctl(MOD)` 恢复 `EPOLLIN`，边沿触发会重新报告此时仍可读的数据。
- **状态统一管理**：`conn_update_events()` 每次根据「是否对端已关、缓冲是否有空位、是否有待发送数据」三项重新计算期望的事件掩码，与当前掩码不同才调用 `epoll_ctl(MOD)`，避免在多处零散地改事件。
- **半关闭**：`read()` 返回 0 时标记 `peer_closed`，停止再读，待剩余输出发完后关闭该连接。
- **信号**：`SIGINT`/`SIGTERM` 只置位 `volatile sig_atomic_t` 标志，`sigaction` 不设 `SA_RESTART` 使阻塞的 `epoll_wait` 返回 `EINTR`，主循环退出并统一关闭所有连接，最后打印连接总数与回显总字节数。`SIGPIPE` 忽略，写已关闭连接返回 `EPIPE` 走正常关闭路径。
- **连接上限**：`MAX_CONNS`（1024）防止 fd 耗尽；超限的新连接直接关闭并打印提示。`struct conn` 用 `calloc` 按连接分配，退出时全部释放。

### 已知边界

- 单线程，每个连接的 64 KiB 缓冲是全量预留（1024 连接约占 64 MiB 虚拟内存，按需触页）；连接数再大应换成池化的小缓冲或动态扩容。
- 只支持 IPv4，不含 TLS，没有空闲连接超时；`EPOLLHUP` 直接关闭，不再发送缓冲中残留的数据（对端已彻底关闭时本就无法送达）。
- `write()` 返回 `EAGAIN` 之外的任何错误都视为连接致命错误，直接关闭。

---

## License

[MIT](LICENSE)
