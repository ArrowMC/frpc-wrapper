# frpc-switcher

frpc 快速启动与跨平台管理工具。一个单文件 C 程序, 提供交互式配置选择器, 支持批量并行启动多个 frpc 实例, Linux 下可注册为 systemd 服务。

## 目录结构

```
./
├── frpc_wrapper          # 本程序 (编译产物)
├── .frpc_last_conf       # 持久化记录 (自动生成, 每行一个 toml 文件名)
├── README.md
└── frp/                  # frp 目录
    ├── frpc (frpc.exe)   # frp 客户端可执行文件
    └── *.toml            # 配置文件
```

## 编译

### Linux (GCC)

```bash
gcc -std=c99 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -O2 -o frpc_wrapper frpc_wrapper.c
```

静态链接 (容器环境):

```bash
gcc -std=c99 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -O2 -static -o frpc_wrapper frpc_wrapper.c
```

### Windows

**MinGW-w64:**

```bash
x86_64-w64-mingw32-gcc -std=c99 -Wall -Wextra -O2 -o frpc_wrapper.exe frpc_wrapper.c
```

**MSVC (Visual Studio 开发者命令提示符):**

```bash
cl /nologo /O2 /W4 /utf-8 /Fe:frpc_wrapper.exe frpc_wrapper.c
```

> **注意**:
> - `/utf-8` **必须**加上, 否则中文注释会触发 C4819 警告, 且运行时中文输出乱码
> - MSVC 输出文件用 `/Fe:` 指定, **不是** GCC 的 `-o`。错误示例: `cl frpc_wrapper.c -o xxx.exe`
> - 源文件带 UTF-8 BOM, 即使忘记 `/utf-8` 也能正确识别编码

## 使用方式

### 交互模式 (全平台)

直接运行程序, 进入交互式配置选择器:

```bash
./frpc_wrapper
```

流程:
1. 检查 `.frpc_last_conf` 是否有上次使用的配置记录, 如有则提示是否直接使用 (Y/n)
2. 扫描 `frp/` 目录下的 `.toml` 文件
3. 显示带序号菜单供选择
4. 支持**批量选择**: `1,2,3` / `1-3` / `all`
5. 持久化选择到 `.frpc_last_conf`, 启动 frpc

### 单选 vs 批量

| 选择数量 | 运行方式 | 输出 |
|----------|----------|------|
| 单选 | 前台阻塞运行 | ANSI 着色 + 时间戳 + 边框 (当前终端直接查看) |
| 批量多选 | 并行后台启动 | Windows: 各自新 CMD 窗口 / **Linux: 各自 screen 会话** |

---

## Linux: 后台管理 (Screen)

批量选择多个配置时, 每个 frpc 实例运行在独立的 **screen 会话**中。Screen 是 Linux 下的终端复用工具, 会话在后台持续运行, 可随时连接查看日志。

### 启动

直接通过交互模式批量选择即可, 程序会自动创建 screen 会话。例如选择 `web.toml` 和 `ssh.toml`:

```
请选择配置: 1,2

后台启动 [web.toml] (screen 会话: frpc-web)...
  -> 使用 screen -r frpc-web 连接查看日志
后台启动 [ssh.toml] (screen 会话: frpc-ssh)...
  -> 使用 screen -r frpc-ssh 连接查看日志

已启动 2 个 frpc 实例。
Screen 会话管理:
  screen -ls              # 列出所有会话
  screen -r frpc-<配置名> # 连接到指定会话
  screen -X -S frpc-<配置名> quit  # 关闭指定会话
```

### 常用命令

```bash
screen -ls                         # 列出所有 screen 会话
screen -r frpc-web                 # 连接到 web 配置的 frpc 日志
screen -r frpc-ssh                 # 连接到 ssh 配置的 frpc 日志
screen -X -S frpc-web quit         # 关闭指定会话 (frpc 进程也会终止)
```

**断开会话**: 在 screen 会话内按 `Ctrl+A` 然后按 `D` 即可 detach, 会话继续在后台运行。

### 安装 Screen

```bash
sudo apt install screen            # Debian / Ubuntu
sudo yum install screen            # RHEL / CentOS
```

---

## Linux: 命令行参数

```
./frpc_wrapper                    交互模式
./frpc_wrapper --daemon           守护进程模式 (读取 .frpc_last_conf 第一条)
./frpc_wrapper install            安装为 systemd 服务 (需 root)
./frpc_wrapper start              启动 systemd 服务
./frpc_wrapper stop               停止 systemd 服务
./frpc_wrapper status             查看 systemd 服务状态
```

### systemd 服务 (可选 — 单实例持久化运行)

如果需要将**某一个**配置注册为开机自启的系统服务, 可使用 systemd 模式:

```bash
sudo ./frpc_wrapper install
```

这会:
1. 生成 `/etc/systemd/system/frpc-wrapper.service`
2. 执行 `systemctl daemon-reload`
3. 执行 `systemctl enable frpc-wrapper.service`

服务启动后读取 `.frpc_last_conf` 的第一个配置, 以 daemon 模式运行。

> **注意**: systemd 服务适用于单个 frpc 实例的持久化部署场景。同时运行多个不同配置的 frpc 实例请使用上方的 **screen 批量模式**。

## 配置文件格式

`frp/` 目录下的 `.toml` 文件为标准 frpc 配置:

```toml
# frp/web.toml
serverAddr = "1.2.3.4"
serverPort = 7000

[[proxies]]
name = "web"
type = "tcp"
localIP = "127.0.0.1"
localPort = 8080
remotePort = 8080
```

## 许可证

MIT
