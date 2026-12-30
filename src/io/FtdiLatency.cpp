#include "io/FtdiLatency.h"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <cfgmgr32.h>

#include <QCoreApplication>
#include <QStringList>

#include <vector>

namespace FtdiLatency {

namespace {

const wchar_t* kFtdibusEnumPath = L"SYSTEM\\CurrentControlSet\\Enum\\FTDIBUS";

struct DeviceMatch {
    QString hwid;
    QString instance;
    QString instanceId;
    int latencyMs = 16;
};

bool readRegString(HKEY key, const wchar_t* name, QString* out)
{
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS)
        return false;
    if (type != REG_SZ || bytes == 0)
        return false;
    std::vector<wchar_t> buf(bytes / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &bytes) != ERROR_SUCCESS)
        return false;
    if (out)
        *out = QString::fromWCharArray(buf.data()).trimmed();
    return true;
}

bool readRegDword(HKEY key, const wchar_t* name, DWORD* out)
{
    DWORD type = 0;
    DWORD value = 0;
    DWORD bytes = sizeof(value);
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &bytes) != ERROR_SUCCESS)
        return false;
    if (type != REG_DWORD || bytes != sizeof(value))
        return false;
    if (out)
        *out = value;
    return true;
}

// 枚举 HKLM\...\Enum\FTDIBUS\<hwid>\<inst>\Device Parameters，按 PortName 匹配
bool findFtdiPort(const QString& portName, DeviceMatch* out, QString* err)
{
    if (err)
        err->clear();
    HKEY hEnum = nullptr;
    LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, kFtdibusEnumPath, 0, KEY_READ, &hEnum);
    if (r != ERROR_SUCCESS) {
        if (r == ERROR_FILE_NOT_FOUND)
            return false; // 本机没有 FTDIBUS 设备
        if (err)
            *err = QStringLiteral("打开 FTDI 设备枚举失败（注册表错误 %1）").arg(r);
        return false;
    }

    bool matched = false;
    for (DWORD hi = 0; !matched; ++hi) {
        wchar_t hwid[256];
        DWORD hlen = DWORD(sizeof(hwid) / sizeof(hwid[0]));
        r = RegEnumKeyExW(hEnum, hi, hwid, &hlen, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS)
            break;
        if (r != ERROR_SUCCESS)
            continue;

        HKEY hHw = nullptr;
        if (RegOpenKeyExW(hEnum, hwid, 0, KEY_READ, &hHw) != ERROR_SUCCESS)
            continue;

        for (DWORD ii = 0; !matched; ++ii) {
            wchar_t inst[256];
            DWORD ilen = DWORD(sizeof(inst) / sizeof(inst[0]));
            const LONG r2 = RegEnumKeyExW(hHw, ii, inst, &ilen, nullptr, nullptr, nullptr, nullptr);
            if (r2 == ERROR_NO_MORE_ITEMS)
                break;
            if (r2 != ERROR_SUCCESS)
                continue;

            const std::wstring dpSub = std::wstring(inst) + L"\\Device Parameters";
            HKEY hDp = nullptr;
            if (RegOpenKeyExW(hHw, dpSub.c_str(), 0, KEY_READ, &hDp) != ERROR_SUCCESS)
                continue;

            QString pn;
            if (readRegString(hDp, L"PortName", &pn) && pn.compare(portName, Qt::CaseInsensitive) == 0) {
                DWORD latency = 16;
                if (!readRegDword(hDp, L"LatencyTimer", &latency))
                    latency = 16; // 缺省即驱动默认值
                out->hwid = QString::fromWCharArray(hwid);
                out->instance = QString::fromWCharArray(inst);
                out->instanceId = QStringLiteral("FTDIBUS\\%1\\%2").arg(out->hwid, out->instance);
                out->latencyMs = int(latency);
                matched = true;
            }
            RegCloseKey(hDp);
        }
        RegCloseKey(hHw);
    }
    RegCloseKey(hEnum);
    return matched;
}

LONG writeLatency(const DeviceMatch& m, int latencyMs)
{
    const std::wstring path = std::wstring(kFtdibusEnumPath) + L"\\" + m.hwid.toStdWString() + L"\\" +
                              m.instance.toStdWString() + L"\\Device Parameters";
    HKEY h = nullptr;
    LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, KEY_READ | KEY_SET_VALUE, &h);
    if (r != ERROR_SUCCESS)
        return r;
    const DWORD v = DWORD(latencyMs);
    r = RegSetValueExW(h, L"LatencyTimer", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
    RegCloseKey(h);
    return r;
}

// 重启设备节点：优先 pnputil（Win10 1903+），失败再退回 CM_Reenumerate_DevNode
bool restartDevice(const DeviceMatch& m, QString* err)
{
    wchar_t sysDir[MAX_PATH] = {};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    const std::wstring pnp = std::wstring(sysDir) + L"\\pnputil.exe";
    const std::wstring cmdline = L"\"" + pnp + L"\" /restart-device \"" + m.instanceId.toStdWString() + L"\"";

    std::vector<wchar_t> cmd(cmdline.begin(), cmdline.end());
    cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(pnp.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                       nullptr, nullptr, &si, &pi)) {
        const DWORD w = WaitForSingleObject(pi.hProcess, 15000);
        DWORD code = 1;
        if (w == WAIT_OBJECT_0)
            GetExitCodeProcess(pi.hProcess, &code);
        else
            TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (w == WAIT_OBJECT_0 && code == 0)
            return true;
    }

    DEVINST dn = 0;
    std::wstring id = m.instanceId.toStdWString();
    CONFIGRET cr = CM_Locate_DevNodeW(&dn, id.data(), CM_LOCATE_DEVNODE_NORMAL);
    if (cr == CR_SUCCESS) {
        cr = CM_Reenumerate_DevNode(dn, CM_REENUMERATE_NORMAL);
        if (cr == CR_SUCCESS)
            return true;
    }
    if (err)
        *err = QStringLiteral("重启 FTDI 设备失败（pnputil / CM_Reenumerate_DevNode 均未成功）");
    return false;
}

} // namespace

Info query(const QString& portName)
{
    Info info;
    const QString port = portName.trimmed();
    if (port.isEmpty())
        return info;
    DeviceMatch m;
    QString err;
    if (findFtdiPort(port, &m, &err)) {
        info.found = true;
        info.latencyMs = m.latencyMs;
        info.instanceId = m.instanceId;
    } else {
        info.error = err;
    }
    return info;
}

int helperMain(const QString& portName, int latencyMs)
{
    if (portName.trimmed().isEmpty() || latencyMs < 1 || latencyMs > 255)
        return 2;
    DeviceMatch m;
    QString err;
    if (!findFtdiPort(portName.trimmed(), &m, &err))
        return 3;
    if (m.latencyMs == latencyMs)
        return 0;
    if (writeLatency(m, latencyMs) != ERROR_SUCCESS)
        return 4;
    if (!restartDevice(m, &err))
        return 5;
    return 0;
}

bool setElevated(const QString& portName, int latencyMs, int timeoutMs,
                 int* exitCodeOut, QString* error)
{
    if (exitCodeOut)
        *exitCodeOut = -1;
    if (error)
        error->clear();

    const QString exe = QCoreApplication::applicationFilePath();
    const QString params = QStringLiteral("--set-ftdi-latency %1 %2").arg(portName).arg(latencyMs);

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    sei.lpFile = reinterpret_cast<LPCWSTR>(exe.utf16());
    sei.lpParameters = reinterpret_cast<LPCWSTR>(params.utf16());
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        const DWORD e = GetLastError();
        if (exitCodeOut)
            *exitCodeOut = int(e);
        if (error) {
            if (e == ERROR_CANCELLED)
                *error = QStringLiteral("已取消管理员授权，未修改。");
            else
                *error = QStringLiteral("无法启动管理员子进程（系统错误 %1）").arg(e);
        }
        return false;
    }

    bool ok = false;
    if (sei.hProcess) {
        const DWORD w = WaitForSingleObject(sei.hProcess, timeoutMs > 0 ? DWORD(timeoutMs) : INFINITE);
        if (w == WAIT_OBJECT_0) {
            DWORD code = 1;
            GetExitCodeProcess(sei.hProcess, &code);
            if (exitCodeOut)
                *exitCodeOut = int(code);
            ok = (code == 0);
            if (!ok && error)
                *error = exitCodeText(int(code));
        } else {
            TerminateProcess(sei.hProcess, 1);
            if (error)
                *error = QStringLiteral("等待管理员子进程超时，已终止。");
        }
        CloseHandle(sei.hProcess);
    } else if (error) {
        *error = QStringLiteral("管理员子进程未返回句柄。");
    }
    return ok;
}

QString exitCodeText(int exitCode)
{
    switch (exitCode) {
    case 0: return QString();
    case 2: return QStringLiteral("参数非法（延迟范围 1~255 ms）");
    case 3: return QStringLiteral("未找到该串口对应的 FTDI 设备（可能已被拔出或非 FTDI 适配器）");
    case 4: return QStringLiteral("写入设备参数失败（注册表无权限或被拒绝）");
    case 5: return QStringLiteral("LatencyTimer 已写入，但重启 FTDI 设备失败，请拔插适配器后生效");
    case ERROR_CANCELLED:
        return QStringLiteral("已取消管理员授权，未修改。");
    default:
        return QStringLiteral("设置失败（退出码 %1）").arg(exitCode);
    }
}

} // namespace FtdiLatency
