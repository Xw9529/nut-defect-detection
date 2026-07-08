#include "logger.h"
#include <QFile>
#include <QTextStream>
#include <QDateTime>
#include <QDir>
#include <QMutex>
#include <QDebug>
#include <iostream>

static QMutex g_logMutex;
static QFile *g_logFile = nullptr;

// Qt 消息拦截器
void customMessageHandler(QtMsgType type, const QMessageLogContext &context, const QString &msg)
{
    Q_UNUSED(type)
    Q_UNUSED(context)
    QMutexLocker locker(&g_logMutex);
    
    QString currentDateTime = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss.zzz");
    QString txt;
    switch (type) {
    case QtDebugMsg:    txt = QString("[%1] [DEBUG] %2").arg(currentDateTime, msg); break;
    case QtInfoMsg:     txt = QString("[%1] [INFO] %2").arg(currentDateTime, msg); break;
    case QtWarningMsg:  txt = QString("[%1] [WARN] %2").arg(currentDateTime, msg); break;
    case QtCriticalMsg: txt = QString("[%1] [ERROR] %2").arg(currentDateTime, msg); break;
    case QtFatalMsg:    txt = QString("[%1] [FATAL] %2").arg(currentDateTime, msg); break;
    }

    // 输出到控制台
    std::cout << txt.toStdString() << std::endl;

    // 输出到文件
    if (g_logFile && g_logFile->isOpen()) {
        QTextStream out(g_logFile);
        out << txt << "\n";
        out.flush();
    }
}

void Logger::init(const QString &logDir)
{
    QDir dir;
    if (!dir.exists(logDir)) {
        dir.mkpath(logDir);
    }

    QString logFileName = QString("%1/app_%2.log").arg(logDir, QDateTime::currentDateTime().toString("yyyyMMdd"));
    g_logFile = new QFile(logFileName);
    
    if (g_logFile->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        qInstallMessageHandler(customMessageHandler);
        qDebug() << "Logger initialized. Log file:" << logFileName;
    } else {
        std::cerr << "Failed to open log file: " << logFileName.toStdString() << std::endl;
    }
}

void Logger::logInfo(const QString &msg) { qDebug().noquote() << msg; }
void Logger::logError(const QString &msg) { qCritical().noquote() << msg; }