#include "io/FtdiLatency.h"
#include "ui/MainWindow.h"

#include <QApplication>

#include <cstring>

int main(int argc, char* argv[])
{
    // 提权子命令：--set-ftdi-latency <COMx> <ms>
    // 由主界面「FTDI 延迟 → 应用」以管理员身份重新启动本 exe 执行，不创建窗口。
    if (argc >= 4 && std::strcmp(argv[1], "--set-ftdi-latency") == 0) {
        bool ok = false;
        const int ms = QString::fromLatin1(argv[3]).toInt(&ok);
        if (!ok)
            return 2;
        return FtdiLatency::helperMain(QString::fromLatin1(argv[2]), ms);
    }

    QApplication app(argc, argv);
    MainWindow w;
    w.show();
    return app.exec();
}
