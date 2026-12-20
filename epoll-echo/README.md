# epoll-echo

单线程、边沿触发（`EPOLLET`）的 TCP 回显服务器，零第三方依赖。

## 文件

| 文件 | 作用 |
| --- | --- |
| `echo_server.c` | 服务器本体：epoll 事件循环、每连接 64 KiB 输出缓冲、背压、半关闭处理 |
| `tests/test_echo.py` | 集成测试（仅 Python 标准库） |
| `Makefile` | `all` / `test` / `clean` |

## 命令

```bash
make                         # 编译 echo_server
./echo_server [port]         # 默认 9000
make test                    # 启动服务器 + 运行集成测试 + 停止服务器
python3 tests/test_echo.py 127.0.0.1 9000
```

冒烟验证：

```bash
printf 'hello\n' | nc 127.0.0.1 9000
```

## 设计一句话

输出缓冲写满时撤掉 `EPOLLIN`、只留 `EPOLLOUT`，把压力交还给内核接收缓冲；排空后再用 `epoll_ctl(MOD)` 重新打开 `EPOLLIN`，靠边沿触发重新捕获期间到达的数据。事件掩码由 `conn_update_events()` 根据连接状态统一推导，不在各处零散修改。

详细设计、测试场景与已知边界见仓库根 [README](../README.md#2-epoll-回显服务器-epoll-echo)。
