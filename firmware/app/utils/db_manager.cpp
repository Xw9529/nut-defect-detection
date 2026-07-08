// 【修复P1-6】数据库管理器：互斥锁保护 + 补充3个查询接口
#include "db_manager.h"
#include <QSqlQuery>
#include <QSqlError>
#include <QSqlRecord>
#include <QDateTime>
#include <QDebug>

DBManager& DBManager::instance() {
    static DBManager inst;
    return inst;
}

DBManager::DBManager(QObject *parent) : QObject(parent) {}

bool DBManager::initDB(const QString &db_path) {
    QMutexLocker lock(&m_dbMutex);
    m_db = QSqlDatabase::addDatabase("QSQLITE");
    m_db.setDatabaseName(db_path);

    if (!m_db.open()) {
        qCritical() << "Failed to open database:" << m_db.lastError().text();
        return false;
    }

    QSqlQuery query;
    QString create_table_sql = R"(
        CREATE TABLE IF NOT EXISTS defect_records (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            timestamp TEXT NOT NULL,
            class_name TEXT NOT NULL,
            confidence REAL NOT NULL,
            level INTEGER DEFAULT 0,
            bbox_x INTEGER,
            bbox_y INTEGER,
            bbox_w INTEGER,
            bbox_h INTEGER,
            image_path TEXT,
            track_id INTEGER DEFAULT -1
        )
    )";

    if (!query.exec(create_table_sql)) {
        qCritical() << "Failed to create table:" << query.lastError().text();
        return false;
    }

    // 兼容旧数据库：尝试添加缺失的列（忽略 ALTER TABLE 已存在的错误）
    query.exec("ALTER TABLE defect_records ADD COLUMN level INTEGER DEFAULT 0");
    query.exec("ALTER TABLE defect_records ADD COLUMN track_id INTEGER DEFAULT -1");

    qDebug() << "Database initialized successfully at" << db_path;
    return true;
}

bool DBManager::insertDefectRecord(const DefectRecord &record, const QString &image_path) {
    QMutexLocker lock(&m_dbMutex);
    QSqlQuery query;
    query.prepare(R"(
        INSERT INTO defect_records (timestamp, class_name, confidence, level, bbox_x, bbox_y, bbox_w, bbox_h, image_path, track_id)
        VALUES (:time, :class, :conf, :level, :x, :y, :w, :h, :img, :tid)
    )");

    query.bindValue(":time", record.timestamp);
    query.bindValue(":class", record.className);
    query.bindValue(":conf", record.confidence);
    query.bindValue(":level", (int)record.level);
    query.bindValue(":x", record.x);
    query.bindValue(":y", record.y);
    query.bindValue(":w", record.w);
    query.bindValue(":h", record.h);
    query.bindValue(":img", image_path);
    query.bindValue(":tid", record.track_id);

    if (!query.exec()) {
        qWarning() << "Failed to insert record:" << query.lastError().text();
        return false;
    }
    return true;
}

// 【修复P1-6】查询最近 N 条记录
QList<DefectRecord> DBManager::getRecentRecords(int count) {
    QMutexLocker lock(&m_dbMutex);
    QList<DefectRecord> results;
    QSqlQuery query;
    query.prepare("SELECT id, timestamp, class_name, confidence, level, bbox_x, bbox_y, bbox_w, bbox_h, image_path, track_id "
                  "FROM defect_records ORDER BY id DESC LIMIT :cnt");
    query.bindValue(":cnt", count);
    if (!query.exec()) {
        qWarning() << "getRecentRecords failed:" << query.lastError().text();
        return results;
    }
    while (query.next()) {
        DefectRecord r;
        r.timestamp  = query.value("timestamp").toString();
        r.className  = query.value("class_name").toString();
        r.confidence = query.value("confidence").toFloat();
        r.level      = static_cast<DefectLevel>(query.value("level").toInt());
        r.x = query.value("bbox_x").toInt();
        r.y = query.value("bbox_y").toInt();
        r.w = query.value("bbox_w").toInt();
        r.h = query.value("bbox_h").toInt();
        r.imagePath  = query.value("image_path").toString();
        r.track_id   = query.value("track_id").toInt();
        results.append(r);
    }
    return results;
}

// 【修复P1-6】按日期范围查询
QList<DefectRecord> DBManager::queryByDateRange(QDate start, QDate end) {
    QMutexLocker lock(&m_dbMutex);
    QList<DefectRecord> results;
    QSqlQuery query;
    query.prepare("SELECT id, timestamp, class_name, confidence, level, bbox_x, bbox_y, bbox_w, bbox_h, image_path, track_id "
                  "FROM defect_records WHERE timestamp >= :start AND timestamp <= :end "
                  "ORDER BY id DESC");
    query.bindValue(":start", start.toString("yyyy-MM-dd") + " 00:00:00");
    query.bindValue(":end",   end.toString("yyyy-MM-dd")   + " 23:59:59");
    if (!query.exec()) {
        qWarning() << "queryByDateRange failed:" << query.lastError().text();
        return results;
    }
    while (query.next()) {
        DefectRecord r;
        r.timestamp  = query.value("timestamp").toString();
        r.className  = query.value("class_name").toString();
        r.confidence = query.value("confidence").toFloat();
        r.level      = static_cast<DefectLevel>(query.value("level").toInt());
        r.x = query.value("bbox_x").toInt();
        r.y = query.value("bbox_y").toInt();
        r.w = query.value("bbox_w").toInt();
        r.h = query.value("bbox_h").toInt();
        r.imagePath  = query.value("image_path").toString();
        r.track_id   = query.value("track_id").toInt();
        results.append(r);
    }
    return results;
}

// 【修复P1-6】当日缺陷等级统计
DBManager::DefectStats DBManager::getDefectStats() {
    QMutexLocker lock(&m_dbMutex);
    DefectStats stats;
    QString today = QDateTime::currentDateTime().toString("yyyy-MM-dd");
    QSqlQuery query;
    query.prepare("SELECT level, COUNT(*) as cnt FROM defect_records "
                  "WHERE timestamp >= :today_start AND timestamp <= :today_end "
                  "GROUP BY level");
    query.bindValue(":today_start", today + " 00:00:00");
    query.bindValue(":today_end",   today + " 23:59:59");
    if (!query.exec()) {
        qWarning() << "getDefectStats failed:" << query.lastError().text();
        return stats;
    }
    while (query.next()) {
        int level = query.value("level").toInt();
        int cnt   = query.value("cnt").toInt();
        stats.totalCount += cnt;
        switch (static_cast<DefectLevel>(level)) {
        case DefectLevel::SERIOUS: stats.seriousCount += cnt; break;
        case DefectLevel::NORMAL:  stats.normalCount  += cnt; break;
        default:                   stats.lightCount   += cnt; break;
        }
    }
    return stats;
}
