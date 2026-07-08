#ifndef CRASH_HANDLER_H
#define CRASH_HANDLER_H

namespace CrashHandler {
    // 在 main.cpp 的最开始调用此函数注册信号
    void install();
}

#endif // CRASH_HANDLER_H