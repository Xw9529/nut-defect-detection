// 【修复P1-1】重写崩溃处理器为异步信号安全实现
//   - sigaction() 替代 signal()，更可靠的信号注册
//   - 信号处理函数仅使用 write() / localtime_r() / _exit() 等异步信号安全函数
//   - backtrace 仅输出原始地址，符号解析由父进程或事后 addr2line 完成
//   - 崩溃日志统一输出到 logs/crash_YYYYMMDD_HHMMSS.log

#include "crash_handler.h"
#include <csignal>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

#ifdef __GLIBC__
#include <execinfo.h>
#endif

// ---- 异步信号安全辅助 ----
static void safe_write_str(int fd, const char* s) {
    if (!s) return;
    size_t len = 0;
    while (s[len]) len++;
    ssize_t ignored = write(fd, s, len);
    (void)ignored;
}

static void safe_write_int(int fd, int val) {
    char buf[32];
    int pos = 0;
    if (val < 0) { buf[pos++] = '-'; val = -val; }
    if (val == 0) { buf[pos++] = '0'; }
    else {
        int start = pos;
        while (val > 0) { buf[pos++] = '0' + (val % 10); val /= 10; }
        // 反转数字部分
        for (int i = start, j = pos - 1; i < j; i++, j--) {
            char t = buf[i]; buf[i] = buf[j]; buf[j] = t;
        }
    }
    buf[pos++] = '\n';
    ssize_t ignored = write(fd, buf, pos);
    (void)ignored;
}

// ---- 信号处理函数（仅使用异步信号安全 API）----
static void crashSignalHandler(int signum, siginfo_t* info, void* /*ucontext*/) {
    // 1. 拼装日志文件名
    time_t now = time(nullptr);
    struct tm tm_buf;
    localtime_r(&now, &tm_buf);                       // 线程安全版本
    char filename[128];
    int fn_len = snprintf(filename, sizeof(filename),
                          "logs/crash_%04d%02d%02d_%02d%02d%02d.log",
                          tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                          tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
    if (fn_len < 0) return;

    // 确保 logs/ 目录存在（mkdir 也是异步信号安全的）
    mkdir("logs", 0755);

    int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        // 最后回退：写 stderr
        fd = STDERR_FILENO;
    }

    // 2. 写入崩溃头
    safe_write_str(fd, "========================================\n");
    safe_write_str(fd, "FATAL CRASH DETECTED!\n");
    safe_write_str(fd, "Signal: "); safe_write_int(fd, signum);
    if (info) {
        safe_write_str(fd, "Fault addr: 0x");
        char addr_buf[32];
        int alen = snprintf(addr_buf, sizeof(addr_buf), "%p", info->si_addr);
        if (alen > 0) { safe_write_str(fd, addr_buf); }
        safe_write_str(fd, "\n");
    }
    safe_write_str(fd, "========================================\n");

    // 3. 栈回溯（仅原始地址 — backtrace_symbols 不是异步信号安全的）
#ifdef __GLIBC__
    safe_write_str(fd, "Call Stack (raw addresses, use 'addr2line -e binary -f -p'):\n");
    const int max_frames = 64;
    void* frames[max_frames];
    int frame_count = backtrace(frames, max_frames);
    for (int i = 0; i < frame_count; ++i) {
        safe_write_str(fd, "  [");
        char idx_buf[8];
        int ilen = snprintf(idx_buf, sizeof(idx_buf), "%d", i);
        if (ilen > 0) { ssize_t ignored2 = write(fd, idx_buf, ilen); (void)ignored2; }
        safe_write_str(fd, "] ");
        char ptr_buf[32];
        int plen = snprintf(ptr_buf, sizeof(ptr_buf), "%p\n", frames[i]);
        if (plen > 0) { ssize_t ignored3 = write(fd, ptr_buf, plen); (void)ignored3; }
    }
#else
    safe_write_str(fd, "Backtrace not available on this libc.\n");
#endif

    if (fd != STDERR_FILENO) close(fd);

    // 4. 恢复默认行为并终止
    struct sigaction sa;
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(signum, &sa, nullptr);
    _exit(128 + signum);  // _exit() 是异步信号安全的
}

void CrashHandler::install() {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crashSignalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;  // 执行一次后恢复默认

    sigaction(SIGSEGV, &sa, nullptr);  // 段错误
    sigaction(SIGABRT, &sa, nullptr);  // abort
    sigaction(SIGFPE,  &sa, nullptr);  // 浮点异常
    sigaction(SIGILL,  &sa, nullptr);  // 非法指令
#ifdef SIGBUS
    /* 竞赛优化：添加SIGBUS信号捕获，ARM平台DMA缓冲区未对齐访问会触发此信号。
     *   SIGBUS在ARM上比x86更常见(NPU DMA / RGA mmap未对齐)，捕获后可辅助故障诊断。 */
    sigaction(SIGBUS,  &sa, nullptr);  // 总线错误(未对齐访问)
#endif
}
