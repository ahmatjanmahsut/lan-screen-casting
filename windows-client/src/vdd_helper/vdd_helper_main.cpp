// LanScreen 虚拟显示设备辅助服务（lsc_vdd_helper.exe）
//
// 背景：安装包内置的 VDD（IddCx）驱动没有“0 块屏”的配置（26.12.3 会把 <count>0</count>
// 强行改成 1），且普通用户进程无权禁用/启用 PnP 设备。本程序由安装器注册为
// LocalSystem 服务，桌面端通过命名管道 \\.\pipe\LanScreenVddHelper 请求启用/停用
// Root\MttVDD 设备节点，从而让虚拟屏幕默认关闭、只在用户选择“扩展”时开启、
// 软件退出时同步关闭。也可直接以管理员身份运行：
//   lsc_vdd_helper.exe status|enable|disable
//
// 管道协议（UTF-8 单行请求，单行应答）：
//   PING    -> PONG
//   STATUS  -> STATE ENABLED | STATE DISABLED | STATE MISSING | STATE ERROR
//   ENABLE  -> OK ENABLED  | ERR <reason>
//   DISABLE -> OK DISABLED | ERR <reason>

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <initguid.h>
#include <devguid.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <sddl.h>
#include <winsvc.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kServiceName[] = L"LanScreenVddHelper";
constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\LanScreenVddHelper";
constexpr wchar_t kHardwareId[] = L"Root\\MttVDD";
// 仅本机交互用户可连接：命令集固定（只开关 Root\MttVDD 设备），不含任意路径/参数。
constexpr wchar_t kPipeSddl[] = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;IU)";

enum class DevState { Missing, Enabled, Disabled, Error };

SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
SERVICE_STATUS g_status{};
HANDLE g_stopEvent = nullptr;

std::wstring toLower(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = wchar_t(c - L'A' + L'a');
    }
    return s;
}

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr,
                                      nullptr);
    if (n <= 0) return {};
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string trimUpper(const std::string& raw) {
    size_t begin = 0;
    size_t end = raw.size();
    while (begin < end && static_cast<unsigned char>(raw[begin]) <= ' ') ++begin;
    while (end > begin && static_cast<unsigned char>(raw[end - 1]) <= ' ') --end;
    std::string out = raw.substr(begin, end - begin);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    }
    return out;
}

struct VddDevice {
    HDEVINFO set = INVALID_HANDLE_VALUE;
    SP_DEVINFO_DATA did{};
    DEVINST devInst = 0;
    std::wstring instanceId;

    VddDevice() { did.cbSize = sizeof(did); }
    VddDevice(const VddDevice&) = delete;
    VddDevice& operator=(const VddDevice&) = delete;
    ~VddDevice() {
        if (set != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(set);
    }
};

bool hardwareIdMatches(HDEVINFO set, SP_DEVINFO_DATA* did) {
    DWORD type = 0;
    DWORD needed = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set, did, SPDRP_HARDWAREID, &type, nullptr, 0,
                                           &needed) &&
        GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return false;
    }
    if (needed == 0) return false;
    std::vector<BYTE> buf(needed + 2 * sizeof(wchar_t), 0);
    if (!SetupDiGetDeviceRegistryPropertyW(set, did, SPDRP_HARDWAREID, &type, buf.data(),
                                           DWORD(buf.size()), &needed)) {
        return false;
    }
    if (type != REG_MULTI_SZ) return false;
    const wchar_t* p = reinterpret_cast<const wchar_t*>(buf.data());
    const size_t maxChars = buf.size() / sizeof(wchar_t);
    size_t pos = 0;
    while (pos < maxChars && p[pos] != L'\0') {
        const std::wstring item(p + pos);
        if (toLower(item) == toLower(kHardwareId)) return true;
        pos += item.size() + 1;
    }
    return false;
}

DevState queryState(DEVINST devInst, ULONG* problemOut = nullptr);

bool findVddDevice(VddDevice* out) {
    if (!out) return false;
    // 优先返回 Enabled/Disabled 的真实设备；Ghost/异常节点只作为兜底（无 HDEVINFO）。
    std::wstring fallbackInstance;
    DEVINST fallbackDev = 0;
    const DWORD flagList[] = {DIGCF_PRESENT, 0};
    for (DWORD flags : flagList) {
        HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, flags);
        if (set == INVALID_HANDLE_VALUE) continue;
        SP_DEVINFO_DATA did{};
        did.cbSize = sizeof(did);
        for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &did); ++i) {
            wchar_t id[512] = {};
            if (!SetupDiGetDeviceInstanceIdW(set, &did, id, DWORD(std::size(id)), nullptr)) {
                continue;
            }
            const std::wstring instance = id;
            if (toLower(instance).rfind(L"root\\display\\", 0) != 0) continue;
            if (!hardwareIdMatches(set, &did)) continue;
            DEVINST dev = 0;
            if (CM_Locate_DevNodeW(&dev, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) continue;
            const DevState state = queryState(dev);
            if (state == DevState::Enabled || state == DevState::Disabled) {
                out->set = set;
                out->did = did;
                out->devInst = dev;
                out->instanceId = instance;
                return true;
            }
            if (fallbackDev == 0) {
                fallbackDev = dev;
                fallbackInstance = instance;
            }
        }
        SetupDiDestroyDeviceInfoList(set);
    }
    if (fallbackDev != 0) {
        out->devInst = fallbackDev;
        out->instanceId = fallbackInstance;
        return true;
    }
    return false;
}

DevState queryState(DEVINST devInst, ULONG* problemOut) {
    if (!devInst) return DevState::Missing;
    ULONG status = 0;
    ULONG problem = 0;
    if (CM_Get_DevNode_Status(&status, &problem, devInst, 0) != CR_SUCCESS) {
        return DevState::Missing;
    }
    if (problemOut) *problemOut = problem;
    if (status & DN_HAS_PROBLEM) {
        return problem == CM_PROB_DISABLED ? DevState::Disabled : DevState::Error;
    }
    return DevState::Enabled;
}

bool waitForState(DEVINST devInst, DevState want, DWORD timeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        if (queryState(devInst) == want) return true;
        if (GetTickCount64() >= deadline) return false;
        Sleep(100);
    }
}

bool propertyChange(VddDevice& dev, DWORD stateChange) {
    SP_PROPCHANGE_PARAMS pcp{};
    pcp.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
    pcp.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
    pcp.StateChange = stateChange;
    pcp.Scope = DICS_FLAG_GLOBAL;
    pcp.HwProfile = 0;
    if (!SetupDiSetClassInstallParamsW(dev.set, &dev.did, &pcp.ClassInstallHeader,
                                       sizeof(pcp))) {
        return false;
    }
    return SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, dev.set, &dev.did) != FALSE;
}

bool enableDevice(std::wstring* error) {
    VddDevice dev;
    if (!findVddDevice(&dev)) {
        if (error) *error = L"虚拟显示设备不存在（Root\\MttVDD）";
        return false;
    }
    const DevState state = queryState(dev.devInst);
    if (state == DevState::Enabled) return true;
    if (state != DevState::Disabled) {
        ULONG problem = 0;
        queryState(dev.devInst, &problem);
        if (error) {
            *error = L"虚拟显示设备状态异常（problem " + std::to_wstring(problem) + L"）";
        }
        return false;
    }
    bool ok = propertyChange(dev, DICS_ENABLE);
    if (!ok) {
        ok = CM_Enable_DevNode(dev.devInst, 0) == CR_SUCCESS;
    }
    if (!ok) {
        if (error) *error = L"启用虚拟显示设备失败（需要管理员权限？）";
        return false;
    }
    if (!waitForState(dev.devInst, DevState::Enabled, 5000)) {
        if (error) *error = L"启用虚拟显示设备超时";
        return false;
    }
    return true;
}

bool disableDevice(std::wstring* error) {
    VddDevice dev;
    if (!findVddDevice(&dev)) {
        if (error) *error = L"虚拟显示设备不存在（Root\\MttVDD）";
        return false;
    }
    const DevState state = queryState(dev.devInst);
    if (state == DevState::Disabled) return true;
    if (state == DevState::Missing) {
        if (error) *error = L"虚拟显示设备不存在（Root\\MttVDD）";
        return false;
    }
    bool ok = propertyChange(dev, DICS_DISABLE);
    if (!ok) {
        const ULONG flags = CM_DISABLE_PERSIST | CM_DISABLE_UI_NOT_OK;
        ok = CM_Disable_DevNode(dev.devInst, flags) == CR_SUCCESS;
    }
    if (!ok) {
        if (error) *error = L"禁用虚拟显示设备失败（需要管理员权限？）";
        return false;
    }
    if (!waitForState(dev.devInst, DevState::Disabled, 4000)) {
        if (error) *error = L"禁用虚拟显示设备超时";
        return false;
    }
    return true;
}

bool pipeAccept(HANDLE pipe, HANDLE stopEvent) {
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;
    BOOL ok = ConnectNamedPipe(pipe, &ov);
    bool connected = false;
    if (ok) {
        connected = true;
    } else {
        const DWORD err = GetLastError();
        if (err == ERROR_PIPE_CONNECTED) {
            connected = true;
        } else if (err == ERROR_IO_PENDING) {
            HANDLE waits[2] = {stopEvent, ov.hEvent};
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (w == WAIT_OBJECT_0 + 1) {
                DWORD dummy = 0;
                connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE) != FALSE;
            } else {
                CancelIoEx(pipe, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(pipe, &ov, &dummy, TRUE);
            }
        }
    }
    CloseHandle(ov.hEvent);
    return connected;
}

bool pipeRead(HANDLE pipe, std::string* out, HANDLE stopEvent, DWORD timeoutMs) {
    out->clear();
    char buf[512] = {};
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;
    DWORD got = 0;
    BOOL ok = ReadFile(pipe, buf, sizeof(buf), nullptr, &ov);
    bool success = false;
    if (ok) {
        if (GetOverlappedResult(pipe, &ov, &got, FALSE)) {
            out->assign(buf, got);
            success = true;
        }
    } else {
        const DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            HANDLE waits[2] = {stopEvent, ov.hEvent};
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
            if (w == WAIT_OBJECT_0 + 1) {
                if (GetOverlappedResult(pipe, &ov, &got, FALSE)) {
                    out->assign(buf, got);
                    success = true;
                }
            } else {
                CancelIoEx(pipe, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(pipe, &ov, &dummy, TRUE);
            }
        }
    }
    CloseHandle(ov.hEvent);
    return success;
}

bool pipeWrite(HANDLE pipe, const std::string& text, HANDLE stopEvent) {
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(pipe, text.data(), DWORD(text.size()), nullptr, &ov);
    bool success = false;
    if (ok) {
        if (GetOverlappedResult(pipe, &ov, &written, FALSE)) success = (written == text.size());
    } else {
        const DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            HANDLE waits[2] = {stopEvent, ov.hEvent};
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 2000);
            if (w == WAIT_OBJECT_0 + 1) {
                if (GetOverlappedResult(pipe, &ov, &written, FALSE)) {
                    success = (written == text.size());
                }
            } else {
                CancelIoEx(pipe, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(pipe, &ov, &dummy, TRUE);
            }
        }
    }
    CloseHandle(ov.hEvent);
    return success;
}

std::string handleCommand(const std::string& raw) {
    const std::string cmd = trimUpper(raw);
    if (cmd == "PING") return "PONG";
    if (cmd == "STATUS") {
        VddDevice dev;
        if (!findVddDevice(&dev)) return "STATE MISSING";
        switch (queryState(dev.devInst)) {
            case DevState::Enabled: return "STATE ENABLED";
            case DevState::Disabled: return "STATE DISABLED";
            case DevState::Missing: return "STATE MISSING";
            default: return "STATE ERROR";
        }
    }
    if (cmd == "ENABLE") {
        std::wstring err;
        if (enableDevice(&err)) return "OK ENABLED";
        return "ERR " + wideToUtf8(err);
    }
    if (cmd == "DISABLE") {
        std::wstring err;
        if (disableDevice(&err)) return "OK DISABLED";
        return "ERR " + wideToUtf8(err);
    }
    return "ERR unknown command";
}

void runPipeServer(HANDLE stopEvent) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(kPipeSddl, SDDL_REVISION_1, &sd,
                                                         nullptr);
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;

    while (WaitForSingleObject(stopEvent, 0) != WAIT_OBJECT_0) {
        HANDLE pipe = CreateNamedPipeW(
            kPipeName, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES, 1024, 1024,
            0, sd ? &sa : nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(200);
            continue;
        }
        if (!pipeAccept(pipe, stopEvent)) {
            CloseHandle(pipe);
            continue;
        }
        std::string request;
        if (pipeRead(pipe, &request, stopEvent, 3000)) {
            std::string reply = handleCommand(request);
            reply.push_back('\n');
            pipeWrite(pipe, reply, stopEvent);
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
    if (sd) LocalFree(sd);
}

DWORD WINAPI controlHandler(DWORD control, DWORD, LPVOID, LPVOID) {
    switch (control) {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            g_status.dwCurrentState = SERVICE_STOP_PENDING;
            g_status.dwWaitHint = 3000;
            SetServiceStatus(g_statusHandle, &g_status);
            if (g_stopEvent) SetEvent(g_stopEvent);
            return NO_ERROR;
        case SERVICE_CONTROL_INTERROGATE:
            SetServiceStatus(g_statusHandle, &g_status);
            return NO_ERROR;
        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

void WINAPI serviceMain(DWORD, LPWSTR*) {
    g_statusHandle = RegisterServiceCtrlHandlerExW(kServiceName, controlHandler, nullptr);
    if (!g_statusHandle) return;

    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = SERVICE_START_PENDING;
    g_status.dwControlsAccepted = 0;
    g_status.dwWaitHint = 3000;
    SetServiceStatus(g_statusHandle, &g_status);

    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stopEvent) {
        g_status.dwCurrentState = SERVICE_STOPPED;
        SetServiceStatus(g_statusHandle, &g_status);
        return;
    }

    g_status.dwCurrentState = SERVICE_RUNNING;
    g_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    g_status.dwWaitHint = 0;
    SetServiceStatus(g_statusHandle, &g_status);

    runPipeServer(g_stopEvent);

    CloseHandle(g_stopEvent);
    g_stopEvent = nullptr;
    g_status.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_statusHandle, &g_status);
}

int printState() {
    VddDevice dev;
    if (!findVddDevice(&dev)) {
        std::puts("MISSING");
        return 0;
    }
    switch (queryState(dev.devInst)) {
        case DevState::Enabled: std::puts("ENABLED"); break;
        case DevState::Disabled: std::puts("DISABLED"); break;
        case DevState::Missing: std::puts("MISSING"); break;
        default: std::puts("ERROR"); break;
    }
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 2 && std::wstring(argv[1]) == L"--service") {
        SERVICE_TABLE_ENTRYW table[] = {
            {const_cast<LPWSTR>(kServiceName), serviceMain},
            {nullptr, nullptr},
        };
        if (!StartServiceCtrlDispatcherW(table)) {
            return 1;
        }
        return 0;
    }

    const std::wstring cmd = argc >= 2 ? toLower(argv[1]) : std::wstring();
    if (cmd == L"status") return printState();
    if (cmd == L"enable" || cmd == L"disable") {
        std::wstring err;
        const bool enable = (cmd == L"enable");
        const bool ok = enable ? enableDevice(&err) : disableDevice(&err);
        if (!ok) {
            std::printf("ERR %s\n", wideToUtf8(err).c_str());
            return 1;
        }
        std::printf("OK %s\n", enable ? "ENABLED" : "DISABLED");
        return 0;
    }

    std::puts("usage: lsc_vdd_helper status|enable|disable|--service");
    return 2;
}
