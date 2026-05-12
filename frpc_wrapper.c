/*
 * frpc_wrapper.c — frpc 快速启动与跨平台管理工具
 * ================================================================
 * 编译命令:
 *   Linux (GCC):
 *     gcc -std=c99 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -O2 -o frpc_wrapper frpc_wrapper.c
 *   Linux (静态链接, 适用于容器环境):
 *     gcc -std=c99 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -O2 -static -o frpc_wrapper frpc_wrapper.c
 *   Windows (MinGW-w64):
 *     x86_64-w64-mingw32-gcc -std=c99 -Wall -Wextra -O2 -o frpc_wrapper.exe frpc_wrapper.c
 *   Windows (MSVC):
 *     cl /nologo /O2 /W4 /utf-8 /Fe:frpc_wrapper.exe frpc_wrapper.c
 * ================================================================
 * 目录结构约定:
 *   ./
 *   ├── frpc_wrapper       # 本程序编译产物
 *   ├── .frpc_last_conf    # 持久化: 记录上次使用的 toml 文件名
 *   └── frp/               # frp 目录
 *       ├── frpc(.exe)     # frp 客户端可执行文件
 *       └── *.toml         # 配置文件
 * ================================================================
 * 启动 frpc 的命令格式: frpc -c config.toml
 *   执行前自动 cd 到 frp/ 目录, 因此 -c 参数直接传配置文件名即可
 *   frpc 输出通过 popen() 管道捕获, 格式化后显示 (ANSI 着色 + 时间戳 + 配置标签 + 边框)
 * ================================================================
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/stat.h>

#ifdef _WIN32
  #include <windows.h>
  #define PATH_SEP        "\\"
  #define FRPC_EXECUTABLE "frpc.exe"
  #define PATH_BUFFER     MAX_PATH
  #define POPEN(cmd, mode) _popen(cmd, mode)
  #define PCLOSE(pipe)     _pclose(pipe)
#else
  #include <unistd.h>
  #include <dirent.h>
  #include <errno.h>
  #define PATH_SEP        "/"
  #define FRPC_EXECUTABLE "frpc"
  #ifndef PATH_MAX
    #define PATH_MAX 4096
  #endif
  #define PATH_BUFFER     PATH_MAX
  #define POPEN(cmd, mode) popen(cmd, mode)
  #define PCLOSE(pipe)     pclose(pipe)
#endif

/* ---- 通用常量 ---- */
#define MAX_CONFIGS      128
#define MAX_FILENAME     256
#define MAX_SELECTION    128
#define LAST_CONF_FILE   ".frpc_last_conf"
#define FRP_DIR          "frp"
#define CMD_BUFFER       (PATH_BUFFER * 2 + 256)
#define INPUT_BUFFER     1024
#define LINE_BUFFER      4096

/* ---- ANSI 颜色转义序列 ---- */
#define ANSI_RESET   "\033[0m"
#define ANSI_RED     "\033[31m"
#define ANSI_YELLOW  "\033[33m"
#define ANSI_DIM     "\033[2m"
#define ANSI_CYAN    "\033[36m"

#define BOX_WIDTH 62

/* ==================== 文件/目录存在性检查 ==================== */

static int file_exists(const char *path)
{
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
#else
    return (access(path, F_OK) == 0);
#endif
}

static int dir_exists(const char *path)
{
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY));
#else
    struct stat st;
    return (stat(path, &st) == 0 && S_ISDIR(st.st_mode));
#endif
}

/* ==================== 获取可执行文件绝对路径 ==================== */

static int get_exe_path(char *buf, size_t size)
{
#ifdef _WIN32
    DWORD len = GetModuleFileNameA(NULL, buf, (DWORD)size);
    if (len == 0 || len >= (DWORD)size) return -1;
    for (DWORD i = 0; i < len; i++)
        if (buf[i] == '\\') buf[i] = '/';
    return 0;
#else
    ssize_t len = readlink("/proc/self/exe", buf, size - 1);
    if (len == -1) return -1;
    buf[len] = '\0';
    return 0;
#endif
}

/* ==================== 从路径中提取目录部分 ==================== */

static void get_dir_part(const char *full_path, char *dir_buf, size_t size)
{
    if (!full_path || !dir_buf || size == 0) return;
    size_t len = strlen(full_path);
    if (len >= size) len = size - 1;
    memcpy(dir_buf, full_path, len);
    dir_buf[len] = '\0';
    for (size_t i = len; i > 0; i--) {
        if (dir_buf[i - 1] == '/' || dir_buf[i - 1] == '\\') {
            dir_buf[i - 1] = '\0';
            return;
        }
    }
    dir_buf[0] = '.';
    dir_buf[1] = '\0';
}

/* ==================== 读取/写入持久化配置 ==================== */

/*
 * 读取 .frpc_last_conf, 每行一个配置文件名, 返回读取到的数量。
 * 自动过滤空行和已不存在的配置文件。
 * 向后兼容旧版单行格式。
 */
static int read_last_conf(char names[][MAX_FILENAME], int max_count)
{
    FILE *fp = fopen(LAST_CONF_FILE, "r");
    if (!fp) return 0;
    int count = 0;
    char line[MAX_FILENAME];
    while (count < max_count && fgets(line, sizeof(line), fp) != NULL) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (len == 0) continue; /* 跳过空行 */
        /* 仅保留仍然存在的配置文件 */
        char full[PATH_BUFFER];
        int w = snprintf(full, sizeof(full), "%s" PATH_SEP "%s", FRP_DIR, line);
        if (w < 0 || (size_t)w >= sizeof(full)) continue;
        if (!file_exists(full)) {
            printf("上次使用的配置 [%s] 已不存在, 已从记录中移除。\n", line);
            continue;
        }
        if (len >= MAX_FILENAME) continue;
        memcpy(names[count], line, len + 1);
        count++;
    }
    fclose(fp);
    /* 如果文件存在但没有有效配置, 删除空文件 */
    if (count == 0) remove(LAST_CONF_FILE);
    return count;
}

/*
 * 写入 .frpc_last_conf, 每行一个配置文件名。
 */
static int save_last_conf(char names[][MAX_FILENAME], int count)
{
    FILE *fp = fopen(LAST_CONF_FILE, "w");
    if (!fp) {
        fprintf(stderr, "错误: 无法写入持久化文件 %s\n", LAST_CONF_FILE);
        return -1;
    }
    for (int i = 0; i < count; i++)
        fprintf(fp, "%s\n", names[i]);
    fclose(fp);
    return 0;
}

/* ==================== 扫描 frp 目录下的 toml 文件 ==================== */

static int scan_toml_files(char names[][MAX_FILENAME], int max_count)
{
    int count = 0;
#ifdef _WIN32
    char pattern[PATH_BUFFER];
    int w = snprintf(pattern, sizeof(pattern), "%s\\*.toml", FRP_DIR);
    if (w < 0 || (size_t)w >= sizeof(pattern)) return 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            if (count >= max_count) { fprintf(stderr, "警告: toml 文件过多\n"); break; }
            size_t nl = strlen(fd.cFileName);
            if (nl >= MAX_FILENAME) { fprintf(stderr, "警告: 文件名过长\n"); continue; }
            memcpy(names[count], fd.cFileName, nl + 1);
            count++;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *dir = opendir(FRP_DIR);
    if (!dir) return 0;
    struct dirent *e;
    while ((e = readdir(dir)) != NULL) {
        const char *nm = e->d_name;
        size_t nl = strlen(nm);
        /* 先做后缀过滤, 避免对每个文件都 stat */
        if (nl <= 5 || strcmp(nm + nl - 5, ".toml") != 0) continue;
        /* 使用 stat 验证是常规文件 (兼容 strict POSIX C, 避免 d_type 扩展) */
        char full_path[PATH_BUFFER];
        int w2 = snprintf(full_path, sizeof(full_path), "%s/%s", FRP_DIR, nm);
        if (w2 < 0 || (size_t)w2 >= sizeof(full_path)) continue;
        struct stat path_st;
        if (stat(full_path, &path_st) != 0 || !S_ISREG(path_st.st_mode)) continue;
        if (count >= max_count) { fprintf(stderr, "警告: toml 文件过多\n"); break; }
        if (nl >= MAX_FILENAME) { fprintf(stderr, "警告: 文件名过长\n"); continue; }
        memcpy(names[count], nm, nl + 1);
        count++;
    }
    closedir(dir);
#endif
    return count;
}

/* ==================== 平台抽象: Windows ANSI 虚拟终端 ==================== */
#ifdef _WIN32
static void enable_virtual_terminal(void)
{
    /* 设置控制台编码为 UTF-8, 解决中文乱码 */
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    /* 启用 ANSI 虚拟终端序列 (颜色支持) */
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h_out == INVALID_HANDLE_VALUE) return;
    DWORD mode = 0;
    if (GetConsoleMode(h_out, &mode)) {
        mode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
        SetConsoleMode(h_out, mode);
    }
}
#endif

/* ==================== 日志级别检测 + 着色 ==================== */
static const char *detect_log_color(const char *line)
{
    if (strstr(line, "[E]") || strstr(line, "[ERRO]")) return ANSI_RED;
    if (strstr(line, "[W]") || strstr(line, "[WARN]")) return ANSI_YELLOW;
    if (strstr(line, "[D]") || strstr(line, "[DEBG]")) return ANSI_DIM;
    return ANSI_RESET;
}

/* ==================== 格式化输出单行日志 ==================== */
static void format_and_print_line(const char *line, const char *config_name)
{
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    char timestamp[16];
    strftime(timestamp, sizeof(timestamp), "%H:%M:%S", tm_info);
    const char *color = detect_log_color(line);
    printf("  %s[%s] [%s] %s" ANSI_RESET "\n", color, timestamp, config_name, line);
    fflush(stdout);
}

/* ==================== 打印边框 ==================== */
static void print_border_top(const char *toml_name)
{
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    char date_str[32];
    strftime(date_str, sizeof(date_str), "%Y-%m-%d %H:%M:%S", tm_info);

    printf("\n" ANSI_CYAN);

    /* 顶边: ╔══...══╗ */
    printf("  \xE2\x95\x94");
    for (int i = 0; i < BOX_WIDTH - 2; i++) printf("\xE2\x95\x90");
    printf("\xE2\x95\x97\n");

    /* 标题行: ║  frpc [config] ── 日期 ║ */
    char title[128];
    int tl = snprintf(title, sizeof(title), "  frpc [%s]", toml_name);
    if (tl < 0) tl = 0;
    int dash = BOX_WIDTH - 2 - tl - 22;
    if (dash < 1) dash = 1;
    printf("  \xE2\x95\x91 %s ", title);
    for (int i = 0; i < dash; i++) printf("\xE2\x94\x80");
    printf(" %s \xE2\x95\x91\n", date_str);

    /* 分隔行: ╠══...══╣ */
    printf("  \xE2\x95\xA0");
    for (int i = 0; i < BOX_WIDTH - 2; i++) printf("\xE2\x95\x90");
    printf("\xE2\x95\xA3\n");

    printf(ANSI_RESET);
    fflush(stdout);
}

static void print_border_bottom(int exit_code)
{
    printf(ANSI_CYAN);
    printf("  \xE2\x95\x9A");
    for (int i = 0; i < BOX_WIDTH - 2; i++) printf("\xE2\x95\x90");
    printf("\xE2\x95\x9D\n");
    printf(ANSI_RESET);
    if (exit_code == 0)
        printf("  进程结束, 返回码: 0\n");
    else
        printf("  " ANSI_RED "进程异常退出, 返回码: %d" ANSI_RESET "\n", exit_code);
    printf("\n");
    fflush(stdout);
}

/* ==================== 执行 frpc (格式化输出) ==================== */
static void run_frpc_formatted(const char *toml_name)
{
    char command[CMD_BUFFER];
    int written;

#ifdef _WIN32
    written = snprintf(command, sizeof(command),
        "cd /d \"%s\" && " FRPC_EXECUTABLE " -c \"%s\" 2>&1",
        FRP_DIR, toml_name);
#else
    written = snprintf(command, sizeof(command),
        "cd \"%s\" && ./" FRPC_EXECUTABLE " -c \"%s\" 2>&1",
        FRP_DIR, toml_name);
#endif

    if (written < 0 || (size_t)written >= sizeof(command)) {
        fprintf(stderr, "错误: 命令拼接溢出, 无法启动 frpc\n");
        return;
    }

    /* 打开管道读取 frpc 输出 */
    FILE *pipe = POPEN(command, "r");
    if (pipe == NULL) {
        fprintf(stderr, "错误: 无法启动 frpc 进程\n");
        return;
    }

    /* 打印顶部边框 */
    print_border_top(toml_name);

    /* 逐行读取并格式化输出 */
    char line[LINE_BUFFER];
    while (fgets(line, sizeof(line), pipe) != NULL) {
        /* 去除行尾换行符, 由 format_and_print_line 统一添加 */
        line[strcspn(line, "\r\n")] = '\0';
        format_and_print_line(line, toml_name);
    }

    /* 关闭管道, 获取退出码 */
    int ret = PCLOSE(pipe);

    /* 打印底部边框 */
    print_border_bottom(ret);
}

/* ==================== 后台启动 frpc (批量并行) ==================== */
/*
 * 在后台启动 frpc, 不捕获输出, 立即返回。
 * 用于批量选择时同时启动多个 frpc 实例。
 * Windows: 每个实例在独立控制台窗口运行, 窗口标题标注配置名
 * Linux:   使用 screen 创建独立会话, 会话名 frpc-<配置名>
 *           可用 screen -r frpc-<配置名> 重新连接查看日志
 */
static void run_frpc_background(const char *toml_name)
{
    char command[CMD_BUFFER];
    int written;

    /* 去掉 .toml 后缀作为窗口标题 / screen 会话名 */
    char tag[MAX_FILENAME];
    size_t tlen = strlen(toml_name);
    if (tlen > 5) tlen -= 5; /* 去掉 .toml */
    if (tlen >= sizeof(tag)) tlen = sizeof(tag) - 1;
    memcpy(tag, toml_name, tlen);
    tag[tlen] = '\0';

#ifdef _WIN32
    written = snprintf(command, sizeof(command),
        "cd /d \"%s\" && start \"frpc-%s\" " FRPC_EXECUTABLE " -c \"%s\"",
        FRP_DIR, tag, toml_name);
#else
    /* screen -dmS: 创建 detached 会话, 不占用当前终端 */
    written = snprintf(command, sizeof(command),
        "cd \"%s\" && screen -dmS \"frpc-%s\" ./" FRPC_EXECUTABLE " -c \"%s\"",
        FRP_DIR, tag, toml_name);
#endif

    if (written < 0 || (size_t)written >= sizeof(command)) {
        fprintf(stderr, "错误: 命令拼接溢出, 无法后台启动 frpc [%s]\n", toml_name);
        return;
    }

#ifdef _WIN32
    printf("后台启动 [%s] (新窗口标题: frpc-%s)...\n", toml_name, tag);
#else
    printf("后台启动 [%s] (screen 会话: frpc-%s)...\n", toml_name, tag);
#endif
    int ret = system(command);
    if (ret != 0) {
        fprintf(stderr, "警告: frpc [%s] 启动可能失败, 返回码: %d\n", toml_name, ret);
#ifdef __linux__
        fprintf(stderr, "  请确认 screen 已安装 (apt install screen / yum install screen)\n");
#endif
    }
#ifdef __linux__
    else
        printf("  -> 使用 screen -r frpc-%s 连接查看日志\n", tag);
#endif
}

/* ==================== Y/n 确认 (支持多配置) ==================== */
static int confirm_last_config(char names[][MAX_FILENAME], int count)
{
    char answer[16];
    printf("检测到上次使用的配置共 %d 个: ", count);
    for (int i = 0; i < count; i++) {
        printf("[%s]", names[i]);
        if (i < count - 1) printf(", ");
    }
    printf("\n是否直接使用? (Y/n): ");
    fflush(stdout);
    if (fgets(answer, sizeof(answer), stdin) == NULL) return 0;
    answer[strcspn(answer, "\r\n")] = '\0';
    return (answer[0] == '\0' || answer[0] == 'Y' || answer[0] == 'y');
}

/* ==================== 批量选择解析 ==================== */
static int parse_selection(const char *input, int selected[], int max_select, int total)
{
    if (!input || !selected) return -1;
    int count = 0;
    const char *p = input;

    /* 全选: a 或 all */
    while (*p == ' ' || *p == '\t') p++;
    if ((strncmp(p, "all", 3) == 0 || strncmp(p, "ALL", 3) == 0 ||
         p[0] == 'a' || p[0] == 'A')) {
        char nx = (p[0] == 'a' || p[0] == 'A') ? p[1] : p[3];
        if (nx == '\0' || nx == '\r' || nx == '\n' || nx == ' ' || nx == '\t') {
            int n = (total < max_select) ? total : max_select;
            for (int i = 0; i < n; i++) selected[i] = i;
            return n;
        }
    }

    /* 逐段解析: 数字, 逗号分隔, 范围 (如 1-3) */
    p = input;
    while (*p && count < max_select) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (*p == '\0' || *p == '\r' || *p == '\n') break;
        char *ep = NULL;
        long sv = strtol(p, &ep, 10);
        if (ep == p || sv < 1 || sv > (long)total) return -1;
        p = ep;
        if (*p == '-') {
            p++;
            long ev = strtol(p, &ep, 10);
            if (ep == p || ev < sv || ev > (long)total) return -1;
            p = ep;
            for (long v = sv; v <= ev && count < max_select; v++)
                selected[count++] = (int)(v - 1);
        } else {
            selected[count++] = (int)(sv - 1);
        }
    }

    if (count == 0) return -1;

    /* 去重 */
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (selected[i] == selected[j]) {
                for (int k = j; k < count - 1; k++) selected[k] = selected[k + 1];
                count--; j--;
            }
        }
    }
    return count;
}

/* ==================== 交互模式主流程 ==================== */
static void interactive_mode(void)
{
    /* 检查 frp 目录和 frpc 可执行文件 */
    if (!dir_exists(FRP_DIR)) {
        fprintf(stderr, "错误: 未找到 frp 目录 \"%s\"。\n"
                        "请确保本程序与 frp 目录位于同一层级。\n", FRP_DIR);
        exit(1);
    }

    char frpc_full[PATH_BUFFER];
    int w = snprintf(frpc_full, sizeof(frpc_full), "%s" PATH_SEP "%s", FRP_DIR, FRPC_EXECUTABLE);
    if (w < 0 || (size_t)w >= sizeof(frpc_full)) {
        fprintf(stderr, "错误: 路径过长\n");
        exit(1);
    }
    if (!file_exists(frpc_full)) {
        fprintf(stderr, "错误: 未找到 frpc 可执行文件 \"%s\"。\n", frpc_full);
        exit(1);
    }

    /* 步骤1: 读取持久化记录 (支持多个配置) */
    char last_tomls[MAX_SELECTION][MAX_FILENAME];
    int last_count = read_last_conf(last_tomls, MAX_SELECTION);

    if (last_count > 0 && confirm_last_config(last_tomls, last_count)) {
        /* 保存并启动所有持久化的配置 */
        if (last_count == 1) {
            printf("正在启动...\n");
            run_frpc_formatted(last_tomls[0]);
        } else {
            printf("正在同时启动 %d 个 frpc 实例...\n", last_count);
            for (int i = 0; i < last_count; i++)
                run_frpc_background(last_tomls[i]);
            printf("\n已启动 %d 个 frpc 实例。\n", last_count);
#ifdef __linux__
            printf("Screen 会话管理:\n");
            printf("  screen -ls              # 列出所有会话\n");
            printf("  screen -r frpc-<配置名> # 连接到指定会话\n");
#endif
        }
        return;
    }

    /* 步骤2: 扫描 toml 文件 */
    char toml_files[MAX_CONFIGS][MAX_FILENAME];
    int count = scan_toml_files(toml_files, MAX_CONFIGS);
    if (count == 0) {
        fprintf(stderr, "错误: 在 frp/ 目录下未找到任何 .toml 配置文件。\n"
                        "请将 .toml 配置文件放入 frp/ 目录后重试。\n");
        exit(1);
    }

    /* 步骤3: 显示菜单 */
    printf("\n");
    printf("  ┌──────────────────────────────┐\n");
    printf("  │    frpc 配置选择器           │\n");
    printf("  ├────┬─────────────────────────┤\n");
    for (int i = 0; i < count; i++)
        printf("  │ %2d │ %-23s │\n", i + 1, toml_files[i]);
    printf("  └────┴─────────────────────────┘\n");
    printf("\n  支持批量选择: 1,2,3  或  1-3  或  all (全选)\n\n");

    /* 步骤4: 读取选择 */
    printf("请选择配置: ");
    fflush(stdout);
    char input[INPUT_BUFFER];
    if (fgets(input, sizeof(input), stdin) == NULL) {
        fprintf(stderr, "输入无效, 退出。\n");
        exit(1);
    }
    int selected[MAX_SELECTION];
    int sel_count = parse_selection(input, selected, MAX_SELECTION, count);
    if (sel_count < 0) {
        fprintf(stderr, "输入无效, 退出。\n");
        exit(1);
    }

    /* 步骤5: 依次启动 */
    printf("\n共选择 %d 个配置:\n", sel_count);
    for (int i = 0; i < sel_count; i++)
        printf("  [%d] %s\n", i + 1, toml_files[selected[i]]);
    printf("\n");

    /* 持久化: 一次性保存所有选中的配置 */
    {
        char save_names[MAX_SELECTION][MAX_FILENAME];
        for (int i = 0; i < sel_count; i++)
            memcpy(save_names[i], toml_files[selected[i]],
                   strlen(toml_files[selected[i]]) + 1);
        save_last_conf(save_names, sel_count);
    }

    if (sel_count == 1) {
        /* 单选: 格式化输出模式 (阻塞, 带边框和着色) */
        const char *cfg = toml_files[selected[0]];
        printf("正在启动配置 [%s]...\n", cfg);
        run_frpc_formatted(cfg);
        printf("\n配置已运行完毕。\n");
    } else {
        /* 多选: 批量并行模式 (同时启动所有实例) */
        printf("正在同时启动 %d 个 frpc 实例...\n", sel_count);
        for (int i = 0; i < sel_count; i++)
            run_frpc_background(toml_files[selected[i]]);
        printf("\n已启动 %d 个 frpc 实例。\n", sel_count);
#ifdef __linux__
        printf("Screen 会话管理:\n");
        printf("  screen -ls              # 列出所有会话\n");
        printf("  screen -r frpc-<配置名> # 连接到指定会话\n");
        printf("  screen -X -S frpc-<配置名> quit  # 关闭指定会话\n");
#endif
    }
}

/* ================================================================
 * ======================= Linux 专属功能 ==========================
 * ================================================================ */
#ifdef __linux__

#define SERVICE_NAME "frpc-wrapper.service"
#define SERVICE_DIR  "/etc/systemd/system"
#define SERVICE_PATH SERVICE_DIR "/" SERVICE_NAME

static void daemon_mode(void)
{
    char toml_names[1][MAX_FILENAME];
    if (read_last_conf(toml_names, 1) <= 0) {
        fprintf(stderr, "frpc_wrapper (--daemon): 未找到 %s 文件。"
                        "请先通过交互模式或手动创建该文件。\n", LAST_CONF_FILE);
        exit(1);
    }
    if (chdir(FRP_DIR) != 0) {
        fprintf(stderr, "frpc_wrapper (--daemon): 无法进入 %s 目录: %s\n",
                FRP_DIR, strerror(errno));
        exit(1);
    }
    execl("./" FRPC_EXECUTABLE, "frpc", "-c", toml_names[0], (char *)NULL);
    fprintf(stderr, "frpc_wrapper (--daemon): execl 失败: %s\n", strerror(errno));
    exit(1);
}

static void install_service(void)
{
    if (geteuid() != 0) {
        fprintf(stderr, "错误: install 命令需要 root 权限。请使用 sudo 运行。\n");
        exit(1);
    }
    char exe_path[PATH_BUFFER];
    if (get_exe_path(exe_path, sizeof(exe_path)) != 0) {
        fprintf(stderr, "错误: 无法获取可执行文件路径\n");
        exit(1);
    }
    char exe_dir[PATH_BUFFER];
    get_dir_part(exe_path, exe_dir, sizeof(exe_dir));

    char sc[2048];
    int written = snprintf(sc, sizeof(sc),
        "[Unit]\n"
        "Description=FRPC Wrapper Service\n"
        "After=network.target\n"
        "\n"
        "[Service]\n"
        "Type=simple\n"
        "ExecStart=%s --daemon\n"
        "WorkingDirectory=%s\n"
        "Restart=always\n"
        "RestartSec=5\n"
        "\n"
        "[Install]\n"
        "WantedBy=multi-user.target\n",
        exe_path, exe_dir);
    if (written < 0 || (size_t)written >= sizeof(sc)) {
        fprintf(stderr, "错误: service 文件内容过长\n");
        exit(1);
    }

    struct stat st;
    if (stat(SERVICE_DIR, &st) != 0) {
        fprintf(stderr, "错误: %s 目录不存在\n", SERVICE_DIR);
        exit(1);
    }
    FILE *fp = fopen(SERVICE_PATH, "w");
    if (!fp) {
        fprintf(stderr, "错误: 无法写入 %s: %s\n", SERVICE_PATH, strerror(errno));
        exit(1);
    }
    fprintf(fp, "%s", sc);
    fclose(fp);
    printf("已生成 service 文件: %s\n", SERVICE_PATH);

    printf("执行 systemctl daemon-reload...\n");
    int ret = system("systemctl daemon-reload");
    if (ret) fprintf(stderr, "警告: daemon-reload 返回: %d\n", ret);

    printf("执行 systemctl enable %s...\n", SERVICE_NAME);
    char cmd[256];
    written = snprintf(cmd, sizeof(cmd), "systemctl enable %s", SERVICE_NAME);
    if (written < 0 || (size_t)written >= sizeof(cmd)) {
        fprintf(stderr, "错误: 命令过长\n");
        exit(1);
    }
    ret = system(cmd);
    if (ret) fprintf(stderr, "警告: enable 返回: %d\n", ret);

    printf("服务安装完成。管理命令:\n");
    printf("  %s start    启动服务\n", exe_path);
    printf("  %s stop     停止服务\n", exe_path);
    printf("  %s status   查看状态\n", exe_path);
}

static void service_control(const char *action)
{
    char cmd[256];
    int written = snprintf(cmd, sizeof(cmd), "systemctl %s %s", action, SERVICE_NAME);
    if (written < 0 || (size_t)written >= sizeof(cmd)) {
        fprintf(stderr, "错误: 命令过长\n");
        exit(1);
    }
    int ret = system(cmd);
    if (ret) exit(1);
}

#endif /* __linux__ */

/* ================================================================
 * =========================== 主函数 =============================
 * ================================================================ */
int main(int argc, char *argv[])
{
    if (argc == 1) {
#ifdef _WIN32
        enable_virtual_terminal();
#endif
        interactive_mode();
        return 0;
    }

#ifdef __linux__
    if (strcmp(argv[1], "--daemon") == 0) { daemon_mode(); return 0; }
    if (strcmp(argv[1], "install")  == 0) { install_service(); return 0; }
    if (strcmp(argv[1], "start")    == 0) { service_control("start");  return 0; }
    if (strcmp(argv[1], "stop")     == 0) { service_control("stop");   return 0; }
    if (strcmp(argv[1], "status")   == 0) { service_control("status"); return 0; }

    fprintf(stderr,
        "用法:\n"
        "  %s                 交互模式 (选择配置文件并启动)\n"
        "  %s --daemon        守护进程模式 (由 systemd 调用)\n"
        "  %s install         安装 systemd 服务\n"
        "  %s start           启动服务\n"
        "  %s stop            停止服务\n"
        "  %s status          查看服务状态\n",
        argv[0], argv[0], argv[0], argv[0], argv[0], argv[0]);
    return 1;
#else
    fprintf(stderr,
        "用法:\n"
        "  %s                 交互模式 (选择配置文件并启动)\n",
        argv[0]);
    return 1;
#endif
}
