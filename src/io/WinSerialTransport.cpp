#include "io/WinSerialTransport.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <chrono>

namespace {

inline qint64 nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

QString lastErrorText(DWORD code)
{
    wchar_t* buf = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    QString msg;
    if (len > 0 && buf)
        msg = QString::fromWCharArray(buf, static_cast<int>(len)).trimmed();
    if (buf)
        LocalFree(buf);
    if (msg.isEmpty())
        msg = QStringLiteral("Win32 错误码 %1").arg(code);
    return msg;
}

// 在 deadlineNs 前等待句柄置位：距截止 >2 ms 粗睡（留 1 ms 余量），末段自旋轮询。
// 返回 1 = 已置位，0 = 到截止，-1 = 等待失败。
int waitHandleUntil(HANDLE h, qint64 deadlineNs)
{
    for (;;) {
        const qint64 remain = deadlineNs - nowNs();
        if (remain <= 0) {
            const DWORD r = WaitForSingleObject(h, 0);
            if (r == WAIT_OBJECT_0)
                return 1;
            return 0;
        }
        DWORD waitMs = 0;
        if (remain > 2000000)
            waitMs = static_cast<DWORD>((remain - 1000000) / 1000000);
        const DWORD r = WaitForSingleObject(h, waitMs);
        if (r == WAIT_OBJECT_0)
            return 1;
        if (r == WAIT_TIMEOUT) {
            if (waitMs == 0)
                YieldProcessor();
            continue;
        }
        return -1;
    }
}

} // namespace

struct WinSerialTransport::Impl {
    HANDLE handle = INVALID_HANDLE_VALUE;
    HANDLE readEvent = nullptr;
    HANDLE writeEvent = nullptr;

    bool isOpen() const { return handle != INVALID_HANDLE_VALUE; }

    void closeHandles()
    {
        if (isOpen()) {
            CancelIoEx(handle, nullptr);
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
        if (readEvent) {
            CloseHandle(readEvent);
            readEvent = nullptr;
        }
        if (writeEvent) {
            CloseHandle(writeEvent);
            writeEvent = nullptr;
        }
    }
};

WinSerialTransport::WinSerialTransport()
    : m_impl(std::make_unique<Impl>())
{
}

WinSerialTransport::~WinSerialTransport()
{
    close();
}

bool WinSerialTransport::open(const SerialConfig& cfg, QString* err)
{
    close();

    const QString port = cfg.portName.trimmed();
    if (port.isEmpty()) {
        if (err)
            *err = QStringLiteral("串口名称为空");
        return false;
    }
    if (cfg.baudRate <= 0) {
        if (err)
            *err = QStringLiteral("波特率无效：%1").arg(cfg.baudRate);
        return false;
    }

    const QString path = QStringLiteral("\\\\.\\") + port;
    HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err)
            *err = QStringLiteral("打开串口 %1 失败：%2").arg(port, lastErrorText(GetLastError()));
        return false;
    }

    bool ok = true;
    QString failMsg;
    do {
        if (!SetupComm(h, 4096, 4096)) {
            failMsg = QStringLiteral("SetupComm 失败：") + lastErrorText(GetLastError());
            ok = false;
            break;
        }
        DCB dcb{};
        dcb.DCBlength = sizeof(DCB);
        if (!GetCommState(h, &dcb)) {
            failMsg = QStringLiteral("GetCommState 失败：") + lastErrorText(GetLastError());
            ok = false;
            break;
        }
        dcb.BaudRate = static_cast<DWORD>(cfg.baudRate);
        dcb.ByteSize = 8;
        switch (cfg.parity) {
        case Parity::None: dcb.Parity = NOPARITY; break;
        case Parity::Even: dcb.Parity = EVENPARITY; break;
        case Parity::Odd:  dcb.Parity = ODDPARITY; break;
        }
        dcb.StopBits = (cfg.stopBits == StopBits::Two) ? TWOSTOPBITS : ONESTOPBIT;
        dcb.fBinary = TRUE;
        dcb.fParity = FALSE;
        dcb.fAbortOnError = FALSE;
        dcb.fDtrControl = DTR_CONTROL_ENABLE;
        dcb.fRtsControl = RTS_CONTROL_ENABLE;
        if (!SetCommState(h, &dcb)) {
            failMsg = QStringLiteral("SetCommState 失败：") + lastErrorText(GetLastError());
            ok = false;
            break;
        }
        COMMTIMEOUTS to{};
        to.ReadIntervalTimeout = MAXDWORD;
        to.ReadTotalTimeoutMultiplier = 0;
        to.ReadTotalTimeoutConstant = 0;
        to.WriteTotalTimeoutMultiplier = 0;
        to.WriteTotalTimeoutConstant = 0;
        if (!SetCommTimeouts(h, &to)) {
            failMsg = QStringLiteral("SetCommTimeouts 失败：") + lastErrorText(GetLastError());
            ok = false;
            break;
        }
        PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);

        HANDLE re = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE we = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!re || !we) {
            failMsg = QStringLiteral("CreateEvent 失败：") + lastErrorText(GetLastError());
            if (re)
                CloseHandle(re);
            if (we)
                CloseHandle(we);
            ok = false;
            break;
        }
        m_impl->readEvent = re;
        m_impl->writeEvent = we;
        m_impl->handle = h;
    } while (false);

    if (!ok) {
        CloseHandle(h);
        if (err)
            *err = failMsg;
        return false;
    }
    return true;
}

void WinSerialTransport::close()
{
    m_impl->closeHandles();
}

bool WinSerialTransport::writeAll(const QByteArray& data, int timeoutMs, QString* err)
{
    if (!m_impl->isOpen()) {
        if (err)
            *err = QStringLiteral("串口未打开");
        return false;
    }
    if (data.isEmpty())
        return true;

    OVERLAPPED ov{};
    ov.hEvent = m_impl->writeEvent;
    ResetEvent(m_impl->writeEvent);

    DWORD written = 0;
    const BOOL wok = WriteFile(m_impl->handle, data.constData(), static_cast<DWORD>(data.size()), &written, &ov);
    if (!wok) {
        const DWORD e = GetLastError();
        if (e != ERROR_IO_PENDING) {
            if (err)
                *err = QStringLiteral("WriteFile 失败：") + lastErrorText(e);
            return false;
        }
        const DWORD waitMs = timeoutMs > 0 ? static_cast<DWORD>(timeoutMs) : 0;
        const DWORD w = WaitForSingleObject(m_impl->writeEvent, waitMs);
        if (w == WAIT_TIMEOUT) {
            CancelIoEx(m_impl->handle, &ov);
            if (err)
                *err = QStringLiteral("写超时（%1 ms）").arg(timeoutMs);
            return false;
        }
        if (w != WAIT_OBJECT_0) {
            if (err)
                *err = QStringLiteral("等待写完成失败：") + lastErrorText(GetLastError());
            return false;
        }
        if (!GetOverlappedResult(m_impl->handle, &ov, &written, FALSE)) {
            if (err)
                *err = QStringLiteral("GetOverlappedResult(写) 失败：") + lastErrorText(GetLastError());
            return false;
        }
    }
    if (written != static_cast<DWORD>(data.size())) {
        if (err)
            *err = QStringLiteral("写字节不完整：%1/%2").arg(written).arg(data.size());
        return false;
    }
    return true;
}

int WinSerialTransport::waitAndRead(QByteArray& out, qint64 deadlineNs)
{
    if (!m_impl->isOpen())
        return -1;
    if (nowNs() >= deadlineNs)
        return 0;

    // 1) 以 OVERLAPPED WaitCommEvent(EV_RXCHAR) 等新字节到达
    if (!SetCommMask(m_impl->handle, EV_RXCHAR))
        return -1;

    OVERLAPPED rov{};
    rov.hEvent = m_impl->readEvent;
    ResetEvent(m_impl->readEvent);

    DWORD evtMask = 0;
    const BOOL wce = WaitCommEvent(m_impl->handle, &evtMask, &rov);
    if (!wce) {
        const DWORD e = GetLastError();
        if (e != ERROR_IO_PENDING)
            return -1;
        const int w = waitHandleUntil(m_impl->readEvent, deadlineNs);
        if (w == 0) {
            // 到截止：取消未决等待并回收，避免遗留操作干扰下一帧
            CancelIoEx(m_impl->handle, &rov);
            DWORD dummy = 0;
            GetOverlappedResult(m_impl->handle, &rov, &dummy, TRUE);
            return 0;
        }
        if (w < 0)
            return -1;
        DWORD dummy = 0;
        if (!GetOverlappedResult(m_impl->handle, &rov, &dummy, FALSE))
            return -1;
    }

    // 2) 把当前可用字节全部读出（COMMTIMEOUTS 已设为零等待，ReadFile 立即返回）
    int total = 0;
    for (;;) {
        OVERLAPPED dov{};
        dov.hEvent = m_impl->readEvent;
        ResetEvent(m_impl->readEvent);
        char tmp[1024];
        DWORD got = 0;
        const BOOL rok = ReadFile(m_impl->handle, tmp, sizeof(tmp), &got, &dov);
        if (!rok) {
            const DWORD e = GetLastError();
            if (e != ERROR_IO_PENDING)
                return total > 0 ? total : -1;
            const DWORD w = WaitForSingleObject(m_impl->readEvent, 100);
            if (w != WAIT_OBJECT_0)
                return total > 0 ? total : -1;
            if (!GetOverlappedResult(m_impl->handle, &dov, &got, FALSE))
                return total > 0 ? total : -1;
        }
        if (got == 0)
            break;
        out.append(tmp, static_cast<int>(got));
        total += static_cast<int>(got);
    }
    return total;
}

void WinSerialTransport::purge()
{
    if (m_impl->isOpen())
        PurgeComm(m_impl->handle, PURGE_RXCLEAR | PURGE_TXCLEAR);
}
