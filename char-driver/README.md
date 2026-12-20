# char-driver

最小可运行 Linux 字符设备驱动：4096 字节共享内核缓冲 + `open/read/write/ioctl`。

## 文件

| 文件 | 作用 |
| --- | --- |
| `chardev_demo.c` | 驱动本体：设备注册、udev 节点创建、读写与 ioctl、出错回滚 |
| `chardev_uapi.h` | 内核与用户态共享的 ioctl 命令与统计结构定义 |
| `tests/test_chardev.c` | 用户态测试程序（24 项检查） |
| `test.sh` | `insmod` → 等待节点（必要时 `mknod` 回退）→ 跑测试 → `rmmod` |
| `Kbuild` / `Makefile` | kbuild 片段与统一构建入口 |

## 命令

```bash
make                         # 编译模块与测试程序
sudo ./test.sh               # 一键加载、测试、卸载（trap 保证卸载）
sudo insmod chardev_demo.ko  # 手动加载，udev 自动产生 /dev/chardev_demo
./tests/test_chardev         # 手动运行测试
sudo rmmod chardev_demo      # 手动卸载
make clean
```

没有 udev 时手动创建节点：

```bash
MAJOR=$(awk '$2=="chardev_demo"{print $1}' /proc/devices)
sudo mknod /dev/chardev_demo c "$MAJOR" 0
```

## ioctl

| 命令 | 参数 | 作用 |
| --- | --- | --- |
| `CHARDEV_IOC_GET_LEN` | `__u32 *` | 当前有效字节数 |
| `CHARDEV_IOC_RESET` | 无 | 缓冲清零，长度置 0 |
| `CHARDEV_IOC_GET_STATS` | `struct chardev_stats *` | 调用次数、读写字节数、打开数快照 |

完整的设计说明、错误回滚顺序和已知边界见仓库根 [README](../README.md#1-字符设备驱动-char-driver)。
