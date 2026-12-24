module;
#include <windows.h>
#include <taskschd.h>
#include <wrl/client.h>
#include <QScopeGuard>
#include <QString>

module kivovik.startup;

import std;

namespace kivovik::startup {
namespace {
void checked(HRESULT result)
{
    if (FAILED(result))
        throw std::runtime_error(std::format("配置登录后启动 Kivovik 失败 (HRESULT 0x{:08X})。", unsigned(result)));
}

auto bstr(const wchar_t* value)
{
    std::unique_ptr<wchar_t, decltype(&SysFreeString)> text(SysAllocString(value), SysFreeString);
    if (!text) throw std::bad_alloc();
    return text;
}
}

void setLogonStart(bool enabled, const std::wstring& owner, const std::wstring& directory)
{
    using Microsoft::WRL::ComPtr;
    const auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (result != RPC_E_CHANGED_MODE) checked(result);
    const auto cleanup = qScopeGuard([&] { if (SUCCEEDED(result)) CoUninitialize(); });
    ComPtr<ITaskService> scheduler;
    checked(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&scheduler)));
    checked(scheduler->Connect({}, {}, {}, {}));
    ComPtr<ITaskFolder> root;
    checked(scheduler->GetFolder(bstr(L"\\").get(), &root));
    const auto name = bstr(L"Kivovik - Desktop");
    ComPtr<IRegisteredTask> existing;
    const auto found = root->GetTask(name.get(), &existing);
    if (SUCCEEDED(found)) {
        ComPtr<ITaskDefinition> definition;
        ComPtr<IActionCollection> actions;
        ComPtr<IAction> action;
        ComPtr<IExecAction> launch;
        LONG count{};
        checked(existing->get_Definition(&definition));
        checked(definition->get_Actions(&actions));
        checked(actions->get_Count(&count));
        checked(actions->get_Item(1, &action));
        checked(action.As(&launch));
        BSTR path{}, args{};
        const auto release = qScopeGuard([&] { SysFreeString(path); SysFreeString(args); });
        checked(launch->get_Path(&path));
        checked(launch->get_Arguments(&args));
        if (count != 1 || !path || !args || _wcsicmp(path, (directory + L"\\Kivovik.exe").c_str())
            || std::wstring_view(args) != L"--after-sign-in")
            throw std::runtime_error("已有同名登录任务指向其他程序，请先检查任务计划程序。");
    } else if (found != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) {
        checked(found);
    }
    if (!enabled) {
        if (!existing) return;
        const auto removed = root->DeleteTask(name.get(), 0);
        if (removed != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) checked(removed);
        return;
    }

    // The interactive token exists only after this user signs in. No password is registered.
    const auto xml = QString::fromUtf8(R"xml(<Task version="1.3" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
<RegistrationInfo><Description>登录 Windows 后启动 Kivovik 界面</Description></RegistrationInfo>
<Triggers><LogonTrigger><UserId>%1</UserId></LogonTrigger></Triggers>
<Principals><Principal id="Owner"><UserId>%1</UserId><LogonType>InteractiveToken</LogonType>
<RunLevel>HighestAvailable</RunLevel></Principal></Principals>
<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries><StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
<ExecutionTimeLimit>PT0S</ExecutionTimeLimit></Settings>
<Actions Context="Owner"><Exec><Command>%2\Kivovik.exe</Command><Arguments>--after-sign-in</Arguments>
<WorkingDirectory>%2</WorkingDirectory></Exec></Actions></Task>)xml")
        .arg(QString::fromStdWString(owner), QString::fromStdWString(directory).toHtmlEscaped()).toStdWString();
    const auto sid = bstr(owner.c_str());
    VARIANT account{};
    account.vt = VT_BSTR;
    account.bstrVal = sid.get();
    ComPtr<IRegisteredTask> task;
    checked(root->RegisterTask(name.get(), bstr(xml.c_str()).get(), existing ? TASK_UPDATE : TASK_CREATE, account, {},
                               TASK_LOGON_INTERACTIVE_TOKEN, {}, &task));
}
}
