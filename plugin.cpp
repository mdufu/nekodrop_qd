// NPP v3 worker. NekoDrop renders the page. The optional buffer slider
// is displayed by the desktop helper only on a foreground page request.
#include "ipc.h"
#include "buffer.h"
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <optional>
#include <thread>
#include <algorithm>

namespace {
using namespace winrt::Windows::Data::Json;
using nm::Command;
using nm::Stage;
using nm::DriverState;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using winrt::hstring;

auto str(const hstring& s) { return JsonValue::CreateStringValue(s); }
auto flag(bool b) { return JsonValue::CreateBooleanValue(b); }
JsonObject obj(std::initializer_list<std::pair<hstring, IJsonValue>> fields) {
    JsonObject result;
    for (const auto& [k,v] : fields) result.SetNamedValue(k, v);
    return result;
}
JsonArray list(std::initializer_list<JsonObject> items) {
    JsonArray result;
    for (const auto& item : items) result.Append(item);
    return result;
}
JsonObject button(const wchar_t* id, const wchar_t* label, bool primary=false, bool disabled=false) {
    return obj({{L"id",str(id)}, {L"label",str(label)}, {L"ariaLabel",str(label)},
                {L"primary",flag(primary)}, {L"disabled",flag(disabled)}});
}
JsonObject section(const wchar_t* title, const JsonArray& rows) {
    return obj({{L"title",str(title)}, {L"rows",rows}});
}
JsonObject row(const hstring& title, const hstring& hint) {
    return obj({{L"kind",str(L"row")}, {L"title",str(title)}, {L"hint",str(hint)}});
}
// In NekoDrop 3.8.2 a tabs widget draws the buttons only. Keep its caption
// in the same native settings group and qualify each spoken option.
void addTabs(JsonArray& rows,const wchar_t* title,std::initializer_list<JsonObject> choices,const wchar_t* hint=L"") {
    JsonArray buttons;
    for (const auto& choice : choices) {
        auto spoken=std::wstring(title)+L"，"+choice.GetNamedString(L"label").c_str();
        choice.SetNamedValue(L"ariaLabel",str(spoken.c_str()));
        buttons.Append(choice);
    }
    rows.Append(row(title,hint));
    rows.Append(obj({{L"kind",str(L"tabs")}, {L"title",str(title)}, {L"buttons",buttons}}));
}

enum class Radio { Checking, Available, Off, Unsupported, Denied, Failed };
enum class CopyState { Ready, Pending, Copied, Denied, Failed };

// The worker is the same binary the user can launch from Explorer. Never use
// --data, a page field, a command line or a URL as the source of the path.
std::wstring assistantFolder() {
    std::wstring path(32768,L'\0');
    const DWORD n=GetModuleFileNameW(nullptr,path.data(),DWORD(path.size()));
    if(!n || n>=path.size()) return {};
    path.resize(n);
    if(path.starts_with(L"\\\\?\\")) path.erase(0,4);
    if(path.size()<4 || !((path[0]>=L'A' && path[0]<=L'Z') || (path[0]>=L'a' && path[0]<=L'z')) ||
       path[1]!=L':' || path[2]!=L'\\' || path.find_first_of(L"\r\n\t\"")!=path.npos) return {};
    const auto last=path.rfind(L'\\');
    if(_wcsicmp(path.c_str()+last+1,L"NekoMouse.exe")) return {};
    path.resize(std::max<size_t>(last,3));
    return path;
}

const std::wstring& packageFolder() {
    static const auto dir=assistantFolder();
    return dir;
}
const wchar_t* diagnostic(Radio radio) {
    switch (radio) {
    case Radio::Checking: return L"正在检查电脑蓝牙…";
    case Radio::Available: return L"蓝牙已开启，支持低功耗外设。";
    case Radio::Off: return L"请打开 Windows 蓝牙后重新检测。";
    case Radio::Unsupported: return L"当前适配器或驱动不支持低功耗蓝牙外设。";
    case Radio::Denied: return L"请在 NekoDrop 的插件设置中允许蓝牙权限。";
    default: return L"无法读取电脑蓝牙状态，请重新检测。";
    }
}
struct View {
    Stage stage;
    Radio radio;
    LONG error;
    int speed, side;
    bool reverse, mapped, detailsMapped, busy;
    bool mapCtrl,keyboard,autoBroadcast,paused;
    nm::Info info;
    CopyState copy;
    bool troubleshooting;
    bool dual;
    std::array<int,2> presets;
    bool pushBack;
    int bufferLevel;
    bool operator==(const View&) const = default;

    bool stopped() const { return stage==Stage::Idle || stage==Stage::Error; }
    bool layoutControls() const {
        return mapped && detailsMapped && info.online && info.revision==nm::helperRevision;
    }
    bool canSetDual() const { return layoutControls() && stopped(); }
    bool canSetPushBack() const {
        return layoutControls() && stage!=Stage::Captured && stage!=Stage::Stopping && !info.testing;
    }
    bool canSetPreset(unsigned index) const {
        return layoutControls() && (index==0 || (index==1 && dual)) &&
               stage!=Stage::Captured && stage!=Stage::Stopping && !info.testing;
    }
    bool connected() const {
        return stage==Stage::Ready || stage==Stage::Captured || stage==Stage::Suspended;
    }
    bool twoScreens() const { return info.dualMode && (info.two || info.side2!=2) && !stopped() && side!=2; }
    bool canPosition(int next) const {
        return mapped && stage!=Stage::Captured && stage!=Stage::Stopping && !info.testing &&
               (next==2 || !twoScreens());
    }
    bool canInstallDriver() const {
        return mapped && detailsMapped && info.online && info.revision==nm::helperRevision &&
               nm::canInstall(info.driver) && nm::safeSetupStage(stage) && !info.testing;
    }
    bool canSetKeyboard() const { return stopped() && info.online && info.keyboardCapable; }
    bool canSetCtrl() const {
        return mapped && keyboard && info.online && info.keyboardCapable && info.revision>=6 &&
               stage!=Stage::Captured && stage!=Stage::Stopping;
    }
    bool typing() const { return stage==Stage::Captured && info.typing; }
    const wchar_t* releaseLabel() const { return typing()?L"释放键鼠":L"释放鼠标"; }
    bool canSetLogin() const {
        return info.online && (info.login || info.revision>=nm::helperRevision) &&
               stage!=Stage::Captured && stage!=Stage::Stopping;
    }
    bool canSetAuto() const {
        return info.online && info.revision==nm::helperRevision &&
               stage!=Stage::Captured && stage!=Stage::Stopping;
    }
    bool inSetup() const { return mapped && stage==Stage::Offline; }
    bool canCopy() const { return inSetup() && copy!=CopyState::Pending && !packageFolder().empty(); }

    // Use the same guards for rendering, tray actions and delayed host clicks.
    bool allows(Command command) const {
        if (stage == Stage::Offline) return false;
        switch (command) {
        case Command::Start: return stopped() && detailsMapped && radio==Radio::Available;
        case Command::Stop: return stage!=Stage::Idle && stage!=Stage::Stopping;
        case Command::Release: return stage==Stage::Captured;
        case Command::Test: return stage==Stage::Ready && radio==Radio::Available && detailsMapped && !info.testing;
        case Command::Grab: return allows(Command::Test) && info.online;
        case Command::Quit: return stopped() && (info.online || !detailsMapped);
        case Command::LoginOn: return canSetLogin() && !info.login;
        case Command::LoginOff: return canSetLogin() && info.login;
        case Command::BufferSlider: return canSetPushBack() && pushBack;
        case Command::RefreshLayout:
            return layoutControls() && side!=2 && !info.testing &&
                   (stage==Stage::Ready || stage==Stage::Suspended);
        default: return false;
        }
    }

    std::wstring direction(int edge) const {
        if(edge<0 || edge>4 || edge==2) return L"虚拟屏尚未就绪。";
        static constexpr wchar_t enter[]=L"右左 下上",back[]=L"左右 上下";
        std::wstring result=L"向";
        result+=enter[edge];
        result+=L"滑入，";
        if(info.revision>=9 && !pushBack) return result+L"按 Esc 返回。";
        result+=L"向";
        result+=back[edge];
        return result+(info.revision>=9?L"持续推回。":L"持续推回约半秒。");
    }
    std::wstring movement() const {
        if(info.testing) return L"正在测试指针，请留意当前设备上是否有移动。";
        if(info.notice==1) return L"手动接管失败。请保持 NekoDrop 在前台，松开鼠标按键后重试。";
        if(info.notice==5) return L"无法确认虚拟屏归属，已暂停自动滑入。可用「手动接管」，按 Esc 退出。";
        if(side==2) return L"虚拟屏已关闭。手动接管后按 Esc 退出。";
        if(nm::canInstall(info.driver)) return L"自动跨屏需安装随附的驱动，也可直接用「手动接管」。";
        if(info.notice==3) return L"虚拟屏未就绪，详见下方「虚拟屏」。可先用手动接管。";
        if(!info.online) return L"滑入虚拟屏即可控制，按 Esc 回电脑。";
        if(info.dualMode) return L"滑入哪块屏就控制哪台设备。手动接管和测试仅用于当前设备。按 Esc 返回。";
        if(info.side==2) return L"正在准备虚拟屏。手动接管后按 Esc 退出。";
        return direction(info.side);
    }
    std::wstring driverHint() const {
        if(info.notice==7) return L"请保持 NekoDrop 在前台，再点「安装驱动」。";
        switch(info.driver) {
        case DriverState::Missing:
            return canInstallDriver()?L"未安装 Amyuni 驱动。已随插件提供，安装需管理员确认。手动接管无需安装。":
                   L"未安装 Amyuni 驱动。请在停止服务或手机连接就绪后安装。";
        case DriverState::Problem:return L"驱动接口异常。请在设备管理器中检查 USB Mobile Monitor Virtual Display。不会重复安装。";
        case DriverState::Installing:return L"请确认 Windows 的管理员提示并阅读驱动许可。取消后仍可手动接管。";
        case DriverState::Restart:return L"驱动已安装，Windows 提示需重启电脑后生效。";
        case DriverState::Cancelled:return L"已取消安装，可继续使用手动接管。";
        case DriverState::Failed: {
            wchar_t msg[96]{};
            swprintf_s(msg,L"驱动安装失败，错误码 0x%08X。请检查 Windows 设备安装限制。",info.displayError);
            return msg;
        }
        case DriverState::Installed:return L"已安装，正在等待 Windows 启动驱动。";
        default:break;
        }
        if(info.notice==5 && side!=2)
            return L"现有虚拟屏可能由旧版助手或远程桌面创建。请先在原程序中关闭该虚拟屏，再点「重新识别」。";
        if(info.notice==3 && side!=2) {
            switch(info.displayError) {
            case ERROR_NOT_FOUND:return L"未找到驱动接口，请等待驱动就绪后再点一次「左侧」或「右侧」。";
            case ERROR_TIMEOUT:return L"驱动已接受请求，但 Windows 未启用新屏幕。请检查显示设置是否为复制模式。";
            case ERROR_ACCESS_DENIED:return L"Windows 拒绝访问虚拟屏驱动。请在电脑本地会话重试。";
            case ERROR_BAD_CONFIGURATION:return L"Windows 未能应用虚拟屏位置。请检查显示设置中的扩展布局。";
            case ERROR_BAD_DEVICE:return L"找不到唯一的 Amyuni 设备接口。请检查虚拟显示适配器是否重复。";
            case 0:return L"虚拟屏未独立扩展或布局发生变化。请在显示设置中检查。";
            default:return L"虚拟屏创建失败，Windows 错误码 "+std::to_wstring(info.displayError)+L"。";
            }
        }
        return {};
    }
    const wchar_t* keyboardHint() const {
        if (typing()) return L"按键正在发往当前设备。按 Esc 返回电脑。";
        if (!info.online) return L"未收到助手详情。请检查是否正在运行旧版助手。";
        if (!info.keyboardCapable) return L"当前仅支持鼠标。请退出旧版助手，再从插件目录启动新版。";
        if (!keyboard) return stopped()?L"默认关闭。开启后，接管时出现绿色提示即可在手机上输入。":L"键盘留在电脑。先停止服务，打开此开关，再开始广播。";
        if (stage==Stage::Ready || stage==Stage::Captured) {
            if (!info.keyboard) return L"手机尚未连接键盘，键盘留在电脑。请重新连接手机蓝牙。";
            if (stage==Stage::Captured) return L"未接管键盘，键盘留在电脑。按 Esc 退出后重试。";
            return L"键盘已连接，接管鼠标时开始输入。按 Esc 返回电脑。";
        }
        if (stage==Stage::Suspended || stage==Stage::Multiple || stage==Stage::Stopping)
            return L"键盘留在电脑。";
        return L"手机连接键盘后，接管鼠标时按键才会发往手机。按 Esc 返回电脑。";
    }
    static std::wstring deviceName(const std::wstring& s) {
        // Use only a compact display name. Never surface a device path or address.
        if(s.empty() || s.size()>28 || s.find_first_of(L":#\\{}")!=s.npos) return L"";
        if(std::all_of(s.begin(),s.end(),[](wchar_t c){
            return (c>=L'0'&&c<=L'9') || (c>=L'a'&&c<=L'f') || (c>=L'A'&&c<=L'F') || c==L'-';
        })) return L"";
        for(auto c:s) if(c<32 || c==127 || (c>=0x202a && c<=0x202e) || (c>=0x2066 && c<=0x2069)) return L"";
        return L" · "+s;
    }
    std::wstring slotTitle(unsigned index) const {
        const auto label=index==0?L"设备 1":L"设备 2";
        return info.names[index]==label?std::wstring(label):label+deviceName(info.names[index]);
    }
    std::wstring device() const {
        return info.dualMode?L" · "+slotTitle(info.slot):deviceName(info.target);
    }
    JsonObject deviceStatus(unsigned index) const {
        const auto edge=index==0?info.side:info.side2;
        const std::wstring hint=stage==Stage::Multiple?L"输入已锁定。":
            !info.ready[index]?(index==1 && !info.two?L"等待第二台设备连接。":L"等待设备连接。"):
            side==2?L"已连接，虚拟屏已关闭。":
            edge!=2?direction(edge):
            info.notice==5?L"已连接，无法确认现有虚拟屏的归属。":
            nm::canInstall(info.driver) || info.driver==DriverState::Problem?L"已连接，请检查下方的虚拟屏驱动。":
            info.notice==3?L"已连接，请在 Windows 显示设置中检查扩展屏和相接边缘。":
            L"已连接，正在准备虚拟屏。";
        return row(slotTitle(index).c_str(),hint.c_str());
    }
    const wchar_t* exitReason() const {
        using nm::ExitCause;
        if(info.revision<9) return nullptr;
        switch(ExitCause(info.notice)) {
        case ExitCause::Push:return L"连续推回";
        case ExitCause::User:return L"主动退出";
        case ExitCause::Focus:return L"窗口或焦点变化";
        case ExitCause::Session:return L"设备连接或输入会话变化";
        case ExitCause::Layout:return L"显示布局改变";
        case ExitCause::Pointer:return L"鼠标输入中断";
        default:return nullptr;
        }
    }
    JsonObject stats() const {
        std::wstring heading=info.boot?L"HID Boot":L"HID Report";
        if(info.motionIntervalMs) heading+=L" · "+std::to_wstring(info.motionIntervalMs)+L" ms";
        if(!info.boot)
            heading+=L" · 滚轮 "+std::to_wstring(info.wheelSteps)+L" 格";
        auto text=L"输入 "+std::to_wstring(info.accepted)+L"   已提交 "+std::to_wstring(info.delivered)+
            L"   失败 "+std::to_wstring(info.failures)+L"   映射读取 "+std::to_wstring(info.mapReads)+L" 次";
        if(const auto why=exitReason()) text.append(L"   上次返回 · ").append(why);
        return row(heading.c_str(),text.c_str());
    }
    JsonObject status() const {
        if (!mapped) return row(L"无法打开插件数据", L"请检查数据目录的写入权限，然后重试。");
        switch (stage) {
        case Stage::Idle:
            if(autoBroadcast && paused)
                return row(L"自动广播已暂停",L"点「开始广播」恢复。重启后也会保留暂停状态。");
            if(autoBroadcast && info.notice==nm::noticeSessionUnavailable)
                return row(L"等待 Windows 解锁",L"确认当前会话已解锁后才能自动广播。");
            return row(L"助手就绪", info.login || !canSetLogin()?L"开始广播后，在手机或平板上连接。":
                    L"开始广播后，在手机或平板上连接。下方可开启「登录时启动」。");
        case Stage::Starting:
            if(info.recoveries) return row(L"正在恢复蓝牙鼠标",L"等待电脑蓝牙恢复。点「停止服务」可取消重试。");
            return row(L"正在启动服务", L"等待 Windows 启用蓝牙鼠标。");
        case Stage::Pairing: return row(L"正在广播", L"等待手机连接。已配对的设备靠近后，请先唤醒屏幕。");
        case Stage::Ready: return row(((info.keyboard?L"键鼠已连接":info.dualMode?L"鼠标已连接":L"1 台设备已订阅鼠标输入")+device()).c_str(),movement().c_str());
        case Stage::Captured:
            if (typing()) return row((L"正在使用键鼠控制"+device()).c_str(),L"按 Esc 返回电脑。");
            if (keyboard) return row((L"仅鼠标正在控制"+device()).c_str(),L"键盘留在电脑，按 Esc 释放鼠标。");
            return row((L"仅鼠标正在控制"+device()).c_str(),L"键盘跟随已关闭，按键留在电脑。按 Esc 释放鼠标。");
        case Stage::Suspended: return row(L"设备已暂停输入", L"请唤醒设备并检查蓝牙连接。");
        case Stage::Multiple: return row(L"输入已锁定",info.dualMode?
            L"第三台设备接入后会暂停输入。请断开额外设备，或停止服务后重新广播以更换设备。":
            L"请断开其他设备，只保留要控制的那一台。");
        case Stage::Error: {
            wchar_t text[128]{};
            swprintf_s(text, L"错误 0x%08lX。请检查蓝牙后重新广播。", DWORD(error));
            return row(L"蓝牙服务异常", text);
        }
        case Stage::Stopping: return row(L"正在停止服务", L"等待蓝牙鼠标断开。");
        default: return row(L"启动后台助手",L"助手已随插件安装。手动启动后，它会在沙盒外处理蓝牙和键鼠输入。");
        }
    }

    JsonArray setup(JsonObject summary) const {
        const auto& folder=packageFolder();
        if(!folder.empty()) {
            const wchar_t* label=copy==CopyState::Pending?L"正在复制…":copy==CopyState::Copied?
                                 L"再次复制":L"复制助手目录";
            summary.SetNamedValue(L"buttons",list({button(L"copyFolder",label,true,!canCopy())}));
        }
        auto rows=list({summary});
        if(copy==CopyState::Denied || copy==CopyState::Failed || folder.empty() || troubleshooting) {
            const auto title=copy==CopyState::Denied?L"未授权写入剪贴板，可手动打开":
                              copy==CopyState::Failed?L"复制未成功，可手动打开":L"助手目录";
            const auto fallback=L"NekoDrop 安装目录下的 plugins\\local.nekomouse 文件夹";
            rows.Append(row(title,!folder.empty() && winrt::to_string(folder).size()<=1024?
                                      folder.c_str():fallback));
        }
        if(!folder.empty() && copy!=CopyState::Denied && copy!=CopyState::Failed)
            rows.Append(row(copy==CopyState::Copied?L"目录已复制":L"打开助手文件夹",
                            L"按 Win + E 打开资源管理器，按 Ctrl + L，在地址栏粘贴目录后按回车。"));
        auto launch=row(L"双击 NekoMouse.exe",L"助手启动后，可在本页开启「登录时启动」和「自动广播」。");
        launch.SetNamedValue(L"buttons",list({button(L"help",troubleshooting?L"收起说明":L"启动没反应")}));
        rows.Append(launch);
        if(troubleshooting)
            rows.Append(row(L"检查启动位置",L"助手没有独立窗口。请从插件目录启动，保持轻点启用。若旧助手仍在运行，请先退出旧版。"));
        return rows;
    }

    static constexpr const wchar_t* presetIds[2][3]={
        {L"size1Windows",L"size1Phone",L"size1Pad"},
        {L"size2Windows",L"size2Phone",L"size2Pad"}
    };
    void addPreset(JsonArray& rows,unsigned index) const {
        const auto title=!dual?L"虚拟屏尺寸":index==0?L"设备 1 的尺寸":L"设备 2 的尺寸";
        const auto preset=presets[index];
        const auto failed=index==0?info.presetFailed:info.presetFailed2;
        const auto disabled=!canSetPreset(index);
        const auto hint=failed && preset?L"驱动或当前布局不支持此尺寸，已沿用原尺寸。":
            !index?L"蓝牙键鼠无法读取屏幕尺寸。手机约为 9∶16，平板约为 4∶3。「沿用 Windows」保留当前尺寸。":L"";
        addTabs(rows,title,{
            button(presetIds[index][0],L"沿用 Windows",preset==0,disabled),
            button(presetIds[index][1],L"手机竖屏",preset==1,disabled),
            button(presetIds[index][2],L"平板横屏",preset==2,disabled)
        },hint);
    }

    JsonArray screens() const {
        JsonArray rows;
        const auto hintDriver=driverHint();
        if(!hintDriver.empty()) {
            auto drive=row(L"虚拟屏驱动",hintDriver.c_str());
            if(canInstallDriver()) drive.SetNamedValue(L"buttons",list({button(L"installDriver",L"安装驱动",true)}));
            rows.Append(drive);
        }
        if(layoutControls()) {
            auto hint=stopped()?L"需蓝牙支持同时连接。两台设备按接入顺序各占一块虚拟屏，第三台接入会暂停输入。":
                      dual?L"本轮广播按连接顺序固定两台设备。第三台接入会暂停输入。停止服务后可关闭。":
                           L"如需分别控制 iPhone 和 iPad，请先停止服务再开启。";
            rows.Append(obj({{L"kind",str(L"switch")},{L"id",str(L"dualMode")},{L"title",str(L"双设备模式")},
                {L"ariaLabel",str(L"双设备模式")},{L"hint",str(hint)},
                {L"checked",flag(dual)},{L"disabled",flag(!canSetDual())}}));
        }
        // Once connected only advertise a live, verified edge. The saved side
        // is the initial placement preference and may no longer be accurate.
        const int position=side==2?2:stopped() || stage==Stage::Offline || stage==Stage::Pairing?side:
                           connected() && info.online?info.side:2;
        std::wstring layoutHint;
        if(twoScreens()) layoutHint=L"两块虚拟屏均可单独调整。";
        else if(!connected()) layoutHint=L"设备连接后才会创建虚拟屏。";
        else if(position==3) layoutHint=L"当前在下方。";
        else if(position==4) layoutHint=L"当前在上方。";
        else if(position==2 && side!=2) layoutHint=L"尚未识别入口。";
        layoutHint+=L"在 Windows「设置 → 系统 → 显示」中拖动虚拟屏并点「应用」。从两屏相接的边缘滑出即可接管。";
        if(info.revision==8) layoutHint+=L"持续推回约半秒或按 Esc 返回。";
        addTabs(rows,L"虚拟屏位置",{
            button(L"right",L"右侧",position==0,!canPosition(0)),
            button(L"left",L"左侧",position==1,!canPosition(1)),
            button(L"off",L"关闭",side==2,!canPosition(2))
        },layoutHint.c_str());
        if(allows(Command::RefreshLayout)) {
            auto refresh=row(L"重新识别入口",L"在 Windows 调整排列后未生效时使用。保留当前屏幕位置。");
            refresh.SetNamedValue(L"buttons",list({button(L"refreshLayout",L"重新识别")}));
            rows.Append(refresh);
        }
        if(layoutControls()) {
            auto hint=pushBack?L"朝电脑所在方向持续推动鼠标或按 Esc 返回。关闭后只用 Esc 返回。":
                               L"按 Esc 返回电脑。蓝牙断开或焦点变化时仍会自动退出。";
            rows.Append(obj({{L"kind",str(L"switch")},{L"id",str(L"pushBack")},{L"title",str(L"连续推回电脑")},
                {L"ariaLabel",str(L"连续推回电脑")},{L"hint",str(hint)},
                {L"checked",flag(pushBack)},{L"disabled",flag(!canSetPushBack())}}));
            const nm::ReturnBuffer limit{bufferLevel};
            const auto bufferHint=std::to_wstring(limit.ms())+L" 毫秒 · "+std::to_wstring(limit.pixels())+
                                  L" 像素。调小更容易返回，调大可减少误退。";
            auto bufferRow=row(L"返回缓冲",bufferHint.c_str());
            const bool adjustable=allows(Command::BufferSlider);
            auto adjust=button(L"bufferSlider",L"调节",false,!adjustable);
            auto reset=button(L"bufferDefault",L"默认",false,!adjustable || bufferLevel==nm::Link::defaultBufferLevel);
            adjust.SetNamedValue(L"ariaLabel",str(L"调节返回缓冲"));
            reset.SetNamedValue(L"ariaLabel",str(L"恢复默认返回缓冲"));
            bufferRow.SetNamedValue(L"buttons",list({adjust,reset}));
            rows.Append(bufferRow);
            addPreset(rows,0);
            if(dual) addPreset(rows,1);
        }
        return rows;
    }

    JsonObject page() const {
        auto summary = status();
        JsonArray controls;
        if (stopped())
            controls.Append(button(L"start",L"开始广播",true,!allows(Command::Start)));
        if (!mapped) controls.Append(button(L"retryData",L"重试读取",true));
        if (allows(Command::Grab)) controls.Append(button(L"grab",L"手动接管",true));
        if (allows(Command::Release)) controls.Append(button(L"release",releaseLabel(),true));
        if (allows(Command::Stop))
            controls.Append(button(L"stop",L"停止服务"));
        if (controls.Size()) summary.SetNamedValue(L"buttons",controls);
        auto radioInfo = row(L"电脑蓝牙", diagnostic(radio));
        radioInfo.SetNamedValue(L"buttons",list({button(L"refresh",L"重新检测",false,radio==Radio::Checking)}));
        auto connection = inSetup()?setup(summary):list({summary});
        if(mapped && !detailsMapped) {
            auto retry=row(L"无法读取助手状态",L"请检查数据目录中 mouse-view-v1.dat 的大小和写入权限，再重试。");
            retry.SetNamedValue(L"buttons",list({button(L"retryData",L"重试读取")}));
            connection.Append(retry);
        }
        if(info.online && info.revision<nm::helperRevision)
            connection.Append(row(L"旧版助手仍在运行",L"可继续使用已有功能。要切换新版，请停止服务，在下方关闭旧版登录启动并退出助手，再按提示启动新版。"));
        else if(info.online && info.revision>nm::helperRevision)
            connection.Append(row(L"后台助手较新",L"建议将轻点插件更新到与助手相同的版本。"));
        if(info.dualMode && (connected() || stage==Stage::Multiple || stage==Stage::Pairing)) {
            connection.Append(deviceStatus(0));
            connection.Append(deviceStatus(1));
        }
        if (stage==Stage::Ready) {
            auto action = row(L"指针测试",L"iPhone 需开启「辅助触控」。只移动指针，不会点击。");
            action.SetNamedValue(L"buttons",list({button(L"test",L"测试指针",false,!allows(Command::Test))}));
            connection.Append(action);
        }
        const bool active=radio!=Radio::Denied && info.online && (stage==Stage::Ready || stage==Stage::Captured);
        if(active || exitReason()) connection.Append(stats());
        if(!active) connection.Append(radioInfo);
        JsonArray pointer;
        addTabs(pointer,L"指针速度",{
            button(L"slow",L"慢速",speed==0,!mapped),
            button(L"normal",L"标准",speed==1,!mapped),
            button(L"fast",L"快速",speed==2,!mapped)
        });
        pointer.Append(obj({{L"kind",str(L"switch")}, {L"id",str(L"reverse")}, {L"title",str(L"反向滚动")},
                            {L"ariaLabel",str(L"反向滚动")}, {L"checked",flag(reverse)}, {L"disabled",flag(!mapped)}}));
        auto keys=list({obj({{L"kind",str(L"switch")},{L"id",str(L"keyboard")},{L"title",str(L"键盘跟随鼠标")},
            {L"ariaLabel",str(L"键盘跟随鼠标")},{L"hint",str(keyboardHint())},
            {L"checked",flag(keyboard)},{L"disabled",flag(!canSetKeyboard())}})});
        if(info.keyboardCapable && info.revision>=6) {
            auto hint=!keyboard?L"开启「键盘跟随鼠标」后可设置。":
                      stage==Stage::Captured?L"按 Esc 返回电脑后可更改。":
                      mapCtrl?L"左右 Ctrl 都用作 ⌘。按住 Ctrl，轻按空格可连续切换输入法。":
                              L"左右 Ctrl 保留原有功能。开启后可用 Ctrl+A 全选、Ctrl+Z 撤销。";
            keys.Append(obj({{L"kind",str(L"switch")},{L"id",str(L"mapCtrl")},
                {L"title",str(L"将 Ctrl 映射为 ⌘ Command")},{L"ariaLabel",str(L"将 Ctrl 映射为 Command")},
                {L"hint",str(hint)},{L"checked",flag(mapCtrl)},{L"disabled",flag(!canSetCtrl())}}));
        }
        if(keyboard && info.keyboardCapable) {
            if(info.revision==5)
                keys.Append(row(L"手机快捷键",L"左右 Ctrl 对应 ⌘，保留 Ctrl+空格切换输入法。"));
            if((info.revision>=6 && mapCtrl) || info.revision==5)
                keys.Append(row(L"手机内编辑",L"Ctrl+A 全选、Ctrl+C 复制、Ctrl+V 粘贴、Ctrl+Z 撤销。仅使用手机剪贴板。"));
            else if(info.revision==4)
                keys.Append(row(L"手机快捷键",L"Ctrl+A 全选、Ctrl+C 复制、Ctrl+V 粘贴。仅使用手机剪贴板。"));
            else if(info.revision==3)
                keys.Append(row(L"手机内复制粘贴",L"键盘切到手机后，按 Ctrl+C 复制、Ctrl+V 粘贴。仅使用手机剪贴板。"));
            keys.Append(row(L"中文输入",L"在 iPhone 或 iPad 上切换输入法和选字。"));
        }
        auto loginHint=info.online && info.revision<nm::helperRevision && !info.login?L"请先切换到插件自带的新版助手。":
                      info.notice==4?L"已有同名启动项。请在旧助手中关闭登录启动，或检查启动文件夹。":
                      info.notice==2?L"未能更改登录启动项。请检查启动文件夹。":
                      L"登录 Windows 后启动助手，等待 NekoDrop 启用轻点。";
        auto assistant=list({obj({{L"kind",str(L"switch")},{L"id",str(L"login")},{L"title",str(L"登录时启动")},
            {L"hint",str(loginHint)},{L"ariaLabel",str(L"登录时启动后台助手")},
            {L"checked",flag(info.login)},{L"disabled",flag(!canSetLogin())}})});
        auto autoHint=autoBroadcast && paused?L"已暂停。点「开始广播」恢复自动广播。":
                      L"助手和插件就绪后开始广播。手动停止后保持暂停。";
        assistant.Append(obj({{L"kind",str(L"switch")},{L"id",str(L"autoBroadcast")},
            {L"title",str(L"自动广播")},{L"ariaLabel",str(L"轻点启用后自动广播")},
            {L"hint",str(autoHint)},{L"checked",flag(autoBroadcast)},{L"disabled",flag(!canSetAuto())}}));
        if(allows(Command::Quit)){
            auto quit=row(L"退出后台助手",L"更新或卸载前请退出助手。卸载前还需关闭登录启动。");
            quit.SetNamedValue(L"buttons",list({button(L"exit",L"退出助手")}));
            assistant.Append(quit);
        }
        auto sections = list({section(stage==Stage::Offline?L"开始使用":L"连接",connection)});
        if (mapped) {
            sections.Append(section(L"虚拟屏",screens()));
            sections.Append(section(L"鼠标",pointer));
        }
        if (stage!=Stage::Offline) {
            sections.Append(section(L"键盘",keys));
            sections.Append(section(L"后台助手",assistant));
        }
        if (stage==Stage::Idle || stage==Stage::Pairing) {
            sections.Append(section(L"首次配对",list({
                row(L"iPhone", L"在「设置 → 辅助功能 → 触控」打开「辅助触控」，进入「设备 → 蓝牙设备」选择电脑。"),
                row(L"iPad", L"在「设置 → 蓝牙」中选择电脑。")
            })));
        }
        auto document = obj({{L"schema",str(L"nekopage/1")}, {L"route",str(L"home")},
                             {L"icon",str(L"phone")}, {L"sections",sections}});
        if (busy) document.SetNamedValue(L"message",str(detailsMapped?L"助手未响应或仍在处理上次操作，请稍后重试。":
                                                          L"重试失败。请检查数据目录是否可写，原有文件已保留。"));
        return document;
    }

    JsonArray menu() const {
        JsonArray items;
        auto add = [&](Command command, const wchar_t* id, const wchar_t* label) {
            if (allows(command)) items.Append(obj({{L"id",str(id)}, {L"label",str(label)}}));
        };
        add(Command::Start,L"start",L"开始广播");
        add(Command::Release,L"release",releaseLabel());
        add(Command::Stop,L"stop",L"停止服务");
        return items;
    }
};

class Worker {
    nm::Link link;
    const std::wstring dataDir;
    std::optional<View> shown;
    hstring menuJson;
    Radio radio = Radio::Checking;
    CopyState copy=CopyState::Ready;
    unsigned seq=0, probeSeq=0, copySeq=0;
    Clock::time_point deadline{}, busyUntil{}, copyDeadline{};
    bool configured=false, troubleshooting=false,autoHandled=false;
    unsigned radioRetries=0;
    Clock::time_point lastProbe{};

    unsigned call(const wchar_t* name, JsonObject message) {
        message.SetNamedValue(L"call", str(name));
        message.SetNamedValue(L"seq", JsonValue::CreateNumberValue(++seq));
        std::cout << winrt::to_string(message.Stringify()) << std::endl;
        return seq;
    }
    void probe() {
        radio = Radio::Checking;
        lastProbe=Clock::now();
        deadline = lastProbe+8s;
        probeSeq = call(L"bluetooth_info",JsonObject{});
    }
    View snapshot() const {
        auto stage=link.status();
        return {stage,radio,link.error(),link.speed(),link.side(),link.reverse(),link.mapped(),link.detailsMapped(),
                Clock::now()<busyUntil,link.mapCtrl(),link.keyboard(),link.autoBroadcast(),link.paused(),
                stage==Stage::Offline ? nm::Info{} : link.info(),
                copy,troubleshooting,link.dualMode(),{link.preset(0),link.preset(1)},link.pushBack(),link.buffer()};
    }
    void autoStart(const View& v) {
        // One attempt per attachment. Never restart a service stopped by a lock,
        // suspend or an engine error in this session.
        if(!v.autoBroadcast || v.paused || v.stage==Stage::Offline) {
            autoHandled=false;
            radioRetries=0;
            return;
        }
        if(autoHandled || v.stage==Stage::Stopping) return;
        if(v.stage!=Stage::Idle) {autoHandled=true;return;}
        if(!v.canSetAuto() || v.info.notice==nm::noticeSessionUnavailable ||
           probeSeq || radio==Radio::Denied) return;
        // At sign-in the Bluetooth adapter can appear after the plugin.
        if(radio!=Radio::Available) {
            constexpr auto delays=std::array{2s,5s,10s,15s};
            if(radioRetries<delays.size() && Clock::now()-lastProbe>=delays[radioRetries]) {
                ++radioRetries;
                probe();
            }
            return;
        }
        if(Clock::now()-lastProbe>30s) {probe();return;}
        if(v.allows(Command::Start) && link.autoReady())
            autoHandled=link.send(Command::AutoStart);
    }
    void reply(const JsonObject& msg) {
        auto ok = msg.GetNamedBoolean(L"ok",false);
        if (copySeq && msg.GetNamedNumber(L"seq",-1)==copySeq) {
            copySeq=0;
            const auto error=msg.GetNamedString(L"error",L"");
            copy=ok?CopyState::Copied:std::wstring_view(error).find(L"permission")!=std::wstring_view::npos?
                CopyState::Denied:CopyState::Failed;
            return;
        }
        if (!probeSeq || msg.GetNamedNumber(L"seq",-1)!=probeSeq) {
            if (!ok) std::cerr << "NekoDrop rejected a UI call. Check ui-bar and ui-menu permissions.\n";
            return;
        }
        probeSeq = 0;
        if (!ok) {
            auto error = msg.GetNamedString(L"error",L"");
            std::wstring_view err{error};
            radio = err.find(L"permission")!=err.npos ? Radio::Denied : Radio::Failed;
        } else if (!msg.GetNamedBoolean(L"on",false)) radio = Radio::Off;
        else if (!msg.GetNamedBoolean(L"server",false) || !msg.GetNamedBoolean(L"le",false))
            radio = Radio::Unsupported;
        else radio = Radio::Available;
    }
    void action(const JsonObject& msg) {
        auto source = msg.GetNamedString(L"source",L"");
        bool page = source==L"page" && msg.GetNamedString(L"route",L"")==L"home";
        if (!page && source!=L"tray") return;
        auto id = msg.GetNamedString(L"id",L"");
        const auto view = snapshot();
        auto send=[&](Command cmd) {
            const bool sent=link.send(cmd);
            busyUntil=sent?Clock::time_point{}:Clock::now()+2s;
            return sent;
        };
        if (page && id==L"refresh" && !probeSeq &&
            !(view.info.online && (view.stage==Stage::Ready || view.stage==Stage::Captured))) probe();
        else if(page && id==L"installDriver" && shown && shown->canInstallDriver() && view.canInstallDriver())
            send(Command::InstallDriver);
        else if(page && id==L"copyFolder" && shown && shown->canCopy() && view.canCopy()) {
            copy=CopyState::Pending;
            copyDeadline=Clock::now()+5s;
            copySeq=call(L"clipboard",obj({{L"text",str(packageFolder().c_str())}}));
        }
        else if(page && id==L"help" && shown && shown->inSetup() && view.inSetup())
            troubleshooting=!troubleshooting;
        else if(page && id==L"retryData" && !view.detailsMapped && shown && !shown->detailsMapped) {
            if(!link.mapped()) link.open(dataDir,true);
            else link.attachInfo(dataDir);
            busyUntil=link.detailsMapped()?Clock::time_point{}:Clock::now()+2s;
        }
        else if (page && (id==L"right" || id==L"left" || id==L"off")) {
            int next=id==L"right" ? 0 : id==L"left" ? 1 : 2;
            if(!view.canPosition(next) || !shown || !shown->canPosition(next)) return;
            link.side(next);
            if(next<2 && link.side()==next && view.info.online && view.info.side!=next &&
               view.stage==Stage::Ready) send(Command::Reposition);
        }
        else if(page && id==L"dualMode" && view.canSetDual() && shown && shown->canSetDual() &&
                msg.HasKey(L"checked") && msg.GetNamedValue(L"checked").ValueType()==JsonValueType::Boolean)
            link.dualMode(msg.GetNamedBoolean(L"checked"));
        else if(page && id==L"pushBack" && view.canSetPushBack() && shown && shown->canSetPushBack() &&
                msg.HasKey(L"checked") && msg.GetNamedValue(L"checked").ValueType()==JsonValueType::Boolean)
            link.pushBack(msg.GetNamedBoolean(L"checked"));
        else if(page && id==L"bufferDefault" && shown && view.allows(Command::BufferSlider) &&
                shown->allows(Command::BufferSlider) && view.bufferLevel!=nm::Link::defaultBufferLevel &&
                shown->bufferLevel!=nm::Link::defaultBufferLevel)
            link.buffer(nm::Link::defaultBufferLevel);
        else if(page && shown && std::wstring_view(id).starts_with(L"size")) {
            for(unsigned index=0;index<2;++index) {
                if(!view.canSetPreset(index) || !shown->canSetPreset(index)) continue;
                for(int value=0;value<3;++value) {
                    if(id==View::presetIds[index][value]) {
                        link.preset(index,value);
                        return;
                    }
                }
            }
        }
        else if(page && id==L"autoBroadcast" && view.canSetAuto() && shown && shown->canSetAuto() &&
                msg.HasKey(L"checked") && msg.GetNamedValue(L"checked").ValueType()==JsonValueType::Boolean) {
            const bool on=msg.GetNamedBoolean(L"checked");
            if(on!=view.autoBroadcast) link.autoBroadcast(on);
        }
        else if(page && id==L"keyboard" && view.canSetKeyboard() && shown && shown->canSetKeyboard() &&
                msg.HasKey(L"checked") && msg.GetNamedValue(L"checked").ValueType()==JsonValueType::Boolean)
            link.keyboard(msg.GetNamedBoolean(L"checked"));
        else if(page && id==L"mapCtrl" && view.canSetCtrl() && shown && shown->canSetCtrl() &&
                msg.HasKey(L"checked") && msg.GetNamedValue(L"checked").ValueType()==JsonValueType::Boolean)
            link.mapCtrl(msg.GetNamedBoolean(L"checked"));
        else if (page && (id==L"slow" || id==L"normal" || id==L"fast"))
            link.settings(id==L"slow" ? 0 : id==L"fast" ? 2 : 1, view.reverse);
        else if (page && id==L"reverse")
            link.settings(view.speed, msg.GetNamedBoolean(L"checked",view.reverse));
        else {
            Command cmd = Command::None;
            if (id==L"start") cmd=Command::Start;
            if (id==L"stop") cmd=Command::Stop;
            if (id==L"release") cmd=Command::Release;
            if (page && id==L"test") cmd=Command::Test;
            if (page && id==L"grab") cmd=Command::Grab;
            if (page && id==L"refreshLayout") cmd=Command::RefreshLayout;
            if (page && id==L"bufferSlider") cmd=Command::BufferSlider;
            if (page && id==L"exit") cmd=Command::Quit;
            if (page && id==L"login" && msg.HasKey(L"checked") &&
                msg.GetNamedValue(L"checked").ValueType()==JsonValueType::Boolean)
                cmd=msg.GetNamedBoolean(L"checked") ? Command::LoginOn:Command::LoginOff;
            if (view.allows(cmd) && shown && shown->allows(cmd)) {
                if(cmd==Command::Stop && view.autoBroadcast) link.pauseAuto(true);
                if(send(cmd) && cmd==Command::Start) {
                    link.pauseAuto(false);
                    autoHandled=true;
                }
            }
        }
    }
public:
    explicit Worker(const std::wstring& data):dataDir(data) { link.open(dataDir,true); }
    void tick() {
        link.heartbeat();
        if (!configured) return;
        if (probeSeq && Clock::now()>deadline) { probeSeq=0; radio=Radio::Failed; }
        if (link.status()!=Stage::Offline) {
            copySeq=0;
            copy=CopyState::Ready;
            troubleshooting=false;
        } else if (copySeq && Clock::now()>copyDeadline) {
            copySeq=0;
            copy=CopyState::Failed;
        }
        auto current = snapshot();
        // A fast restart after permission changes may keep the same helper
        // alive across worker heartbeats. Stop even if the page did not change.
        if(radio==Radio::Denied && !current.stopped() && current.allows(Command::Stop))
            link.send(Command::Stop);
        autoStart(current);
        if (current==shown) return;
        call(L"set_page",obj({{L"page",current.page()}}));
        auto tray = current.menu();
        auto json = tray.Stringify();
        if (json != menuJson) {
            call(L"set_menu",obj({{L"tray",tray},{L"peer",JsonArray{}}}));
            menuJson = json;
        }
        shown = current;
    }
    bool receive(const std::string& line) {
        JsonObject msg{nullptr};
        if (!JsonObject::TryParse(winrt::to_hstring(line),msg)) return true;
        auto type = msg.GetNamedString(L"do",L"");
        if (type==L"quit") return false;
        if (type==L"config" && !configured) { configured=true; probe(); }
        else if (configured && type==L"reply") reply(msg);
        else if (configured && type==L"ui_action") action(msg);
        tick();
        return true;
    }
};
}

int runPlugin(int argc, wchar_t** argv) {
    try {
        winrt::init_apartment();
        std::wstring data;
        for (int i=1; i+1<argc; i+=2) if (std::wstring_view(argv[i])==L"--data") data=argv[i+1];
        Worker worker(data);
        std::mutex guard;
        // stdin blocks even while the host UI is hidden. Keep IPC alive and publish only changes.
        std::jthread heartbeat([&](std::stop_token stop) {
            winrt::init_apartment();
            while (!stop.stop_requested()) {
                std::this_thread::sleep_for(250ms);
                if (stop.stop_requested()) break;
                std::lock_guard lock(guard);
                try { worker.tick(); }
                catch (const winrt::hresult_error&) { std::cerr << "Failed to update status.\n"; }
            }
        });
        std::string line;
        while (std::getline(std::cin,line)) {
            std::lock_guard lock(guard);
            try { if (!worker.receive(line)) break; }
            catch (const winrt::hresult_error&) { std::cerr << "Invalid NPP message.\n"; }
        }
        return 0;
    } catch (...) {
        std::cerr << "Could not start the Neko Mouse worker.\n";
        return 1;
    }
}
