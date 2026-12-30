#pragma once

#include "PollTypes.h"

#include <QString>
#include <QVector>

struct CsvExportResult {
    bool ok = false;
    QString detailPath;
    QString summaryPath;
    QString error;
};

// 帧明细 CSV + 汇总 CSV 写出（UTF-8 with BOM，CRLF 行结束，数字 3 位小数）
class CsvExporter {
public:
    // 由帧明细路径推导汇总路径：<name>.csv → <name>_summary.csv
    static QString summaryPathFor(const QString& detailPath);

    // 同时写出帧明细与汇总；任一失败返回 ok=false 并写 error
    static CsvExportResult exportAll(const QString& detailPath,
                                     const QVector<FrameRecord>& records,
                                     const Snapshot& snap);
};
