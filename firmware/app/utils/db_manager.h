#ifndef DB_MANAGER_H
#define DB_MANAGER_H

// =====================================================================
// db_manager.h — 数据库管理器（Layer 2 纯业务层，无Q_OBJECT）
//
// 本类不使用元对象系统（无信号/槽），仅作为数据访问层单例。
// 可自由引入 data_structs.h，不触发 moc 扫描。
// =====================================================================

#include <QObject>
#include <QSqlDatabase>
#include <QMutex>
#include <QList>
#include <QDate>
#include "common/data_structs.h"

class DBManager : public QObject {
public:
    static DBManager& instance();

    bool initDB(const QString &db_path = "defect_data.db");
    bool insertDefectRecord(const DefectRecord &result, const QString &image_path);

    // 查询接口
    QList<DefectRecord> getRecentRecords(int count = 500);      // 最近N条记录
    QList<DefectRecord> queryByDateRange(QDate start, QDate end); // 按日期范围查询
    struct DefectStats {                                         // 缺陷统计
        int totalCount = 0;
        int seriousCount = 0;
        int normalCount = 0;
        int lightCount = 0;
    };
    DefectStats getDefectStats();                                // 当日缺陷等级统计

private:
    explicit DBManager(QObject *parent = nullptr);
    QSqlDatabase m_db;
    QMutex m_dbMutex;   // 互斥锁保护所有 DB 操作
};

#endif // DB_MANAGER_H
