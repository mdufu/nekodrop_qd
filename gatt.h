#pragma once
#include "ipc.h"
#include "protocol.h"
#include "keyboard.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.GenericAttributeProfile.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Devices.Radios.h>
#include <winrt/Windows.Storage.Streams.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <map>
#include <mutex>
#include <span>
#include <stdexcept>

namespace nm::ble {
using namespace winrt;
using namespace Windows::Devices::Bluetooth;
using namespace Windows::Devices::Bluetooth::GenericAttributeProfile;
using namespace Windows::Storage::Streams;
using namespace std::chrono_literals;
using Prop = GattCharacteristicProperties;
using Ad = GattServiceProviderAdvertisementStatus;
constexpr auto encrypted = GattProtectionLevel::EncryptionRequired;

inline guid uuid(uint16_t id) {
    return guid{id,0,0x1000,{0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb}};
}
inline IBuffer bytes(std::span<const uint8_t> data) {
    Buffer buf(static_cast<uint32_t>(data.size()));
    buf.Length(buf.Capacity());
    std::copy(data.begin(),data.end(),buf.data());
    return buf;
}
inline IBuffer reportBytes(Report const& r,nm::hid::Format format,bool boot) {
    return format==nm::hid::Format::Wide && !boot
        ? bytes(nm::hid::widePayload(r))
        : bytes(nm::hid::payload(r,boot || format==nm::hid::Format::Basic));
}
inline void check(BluetoothError error, const wchar_t* action) {
    if (error != BluetoothError::Success)
        throw hresult_error(hresult(0x80040200u + unsigned(error)),action);
}
template<typename Op>
auto finish(Op op, std::chrono::milliseconds timeout = 5s) {
    // Only MTA threads wait for the Bluetooth stack.
    if (op.wait_for(timeout)==Windows::Foundation::AsyncStatus::Started) {
        op.Cancel();
        throw hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT),L"蓝牙请求超时");
    }
    return op.GetResults();
}
inline GattServiceProvider service(uint16_t id) {
    auto r=finish(GattServiceProvider::CreateAsync(uuid(id)));
    check(r.Error(), id==0x1812 ? L"无法创建 HID 服务" : L"无法创建电量服务");
    return r.ServiceProvider();
}
inline GattLocalCharacteristic characteristic(GattServiceProvider const& sp, uint16_t id,
        Prop flags, std::span<const uint8_t> value={}) {
    GattLocalCharacteristicParameters p;
    p.CharacteristicProperties(flags);
    p.ReadProtectionLevel(encrypted);
    p.WriteProtectionLevel(encrypted);
    if (!value.empty()) p.StaticValue(bytes(value));
    auto r=finish(sp.Service().CreateCharacteristicAsync(uuid(id),p));
    check(r.Error(),L"无法创建加密蓝牙特征");
    return r.Characteristic();
}
inline GattLocalDescriptor reportReference(GattLocalCharacteristic const& ch,
                                            std::array<uint8_t,2> reference) {
    GattLocalDescriptorParameters p;
    p.ReadProtectionLevel(encrypted);
    p.WriteProtectionLevel(encrypted);
    p.StaticValue(bytes(reference));
    auto desc=finish(ch.CreateDescriptorAsync(uuid(0x2908),p));
    check(desc.Error(),L"无法创建 HID 报告引用");
    return desc.Descriptor();
}
inline bool reportConfigured(GattLocalCharacteristic const& ch,GattLocalDescriptor const& ref,
                             std::array<uint8_t,2> reference,unsigned length) {
    bool found=false;
    for (auto const& d:ch.Descriptors()) found |= d.Uuid()==uuid(0x2908);
    return found && ref.ReadProtectionLevel()==encrypted &&
        ch.ReadProtectionLevel()==encrypted && ch.CharacteristicProperties()==(Prop::Read|Prop::Notify) &&
        ref.StaticValue().Length()==reference.size() &&
        std::equal(reference.begin(),reference.end(),ref.StaticValue().data()) &&
        ch.StaticValue().Length()==length;
}
// Ignore only sessions that are definitely closed. A missing session or
// unreadable ID is not evidence that this device has disconnected.
inline std::optional<GattSessionStatus> life(auto const& session) {
    if (session) try { return session.SessionStatus(); }
    catch (hresult_error const& e) {
        if (e.code()==RO_E_CLOSED) return GattSessionStatus::Closed;
    }
    return {};
}
template<class Session> struct DeviceState {
    Session session{nullptr};
    std::optional<uint8_t> mode;
    bool suspended=false;
    nm::hid::MapProgress progress;
    bool expire() {
        if (life(session)!=GattSessionStatus::Closed) return false;
        session=Session{nullptr};
        suspended=false;
        mode.reset();
        progress.contiguous=0;
        return true;
    }
    bool write(Session const& current, bool protocol, uint8_t v) {
        // A write on the new link can precede the next subscription poll.
        bool changed=expire();
        session=current;
        if (protocol) {
            changed=changed || mode!=v;
            mode=v;
        } else {
            changed=changed || suspended!=(v==0);
            suspended=v==0;
        }
        return changed;
    }
};
struct Events {
    nm::hid::Format format=nm::hid::Format::Basic; // Fixed before registration.
    std::atomic<unsigned> revision{0};
    std::atomic<int> adError{0};
    std::atomic<ULONGLONG> lastRequest{0};
    using Device=DeviceState<GattSession>;
    std::mutex mu;
    std::map<hstring,Device> devices;
    void write(GattSession const& session, bool protocol, uint8_t v) {
        auto id=session.DeviceId().Id();
        if (id.empty() || v>1) return;
        std::lock_guard lk(mu);
        if (life(session)==GattSessionStatus::Active && devices[id].write(session,protocol,v))
            ++revision;
    }
    void readMap(hstring const& id,size_t offset,size_t size,size_t total) {
        std::lock_guard lk(mu);
        devices[id].progress.responded(offset,size,total);
    }
    Device state(hstring const& id) {
        std::lock_guard lk(mu);
        auto it=devices.find(id);
        if (it==devices.end()) return {};
        auto& d=it->second;
        if (d.expire()) ++revision;
        return d;
    }
};
inline event_token onWrite(GattLocalCharacteristic const& ch, std::shared_ptr<Events> events, bool mode) {
    return ch.WriteRequested([e=events,mode](auto const&, GattWriteRequestedEventArgs const& args){
        e->lastRequest.store(GetTickCount64());
        try {
            auto def=args.GetDeferral();
            try {
                auto req=finish(args.GetRequestAsync(),2s);
                if (req && !req.Offset() && req.Value().Length()==1) {
                    auto val=req.Value();
                    e->write(args.Session(),mode,val.data()[0]);
                }
            } catch (...) {}
            def.Complete();
        } catch (...) {}
    });
}
inline event_token onRead(GattLocalCharacteristic const& ch, std::shared_ptr<Events> events, bool mode) {
    return ch.ReadRequested([e=events,mode](auto const&, GattReadRequestedEventArgs const& args){
        e->lastRequest.store(GetTickCount64());
        try {
            auto def=args.GetDeferral();
            try {
                auto req=finish(args.GetRequestAsync(),2s);
                if (req) {
                    auto id=args.Session().DeviceId().Id();
                    std::array<uint8_t,1> selected{1};
                    if (mode) selected[0]=e->state(id).mode.value_or(uint8_t(1));
                    auto data=mode ? std::span<const uint8_t>(selected) : nm::hid::descriptor(e->format);
                    auto offset=req.Offset();
                    auto part=hid::part(data,offset,req.Length());
                    if (!part) req.RespondWithProtocolError(0x07); // ATT Invalid Offset
                    else {
                        req.RespondWithValue(bytes(*part));
                        if (!mode) e->readMap(id,offset,part->size(),data.size());
                    }
                }
            } catch (...) {}
            def.Complete();
        } catch (...) {}
    });
}
struct Peer {
    Stage stage = Stage::Pairing;
    GattSubscribedClient client{nullptr};
    hstring id;
    unsigned revision = 0;
    std::wstring name;
    bool boot=false, dual=false;
    unsigned mapReads=0;
    bool keyboard=false;
    GattSubscribedClient keyboardClient{nullptr};
};

template<class Client> struct Subscribers {
    Client client{nullptr};
    hstring id;
    bool unknown=false, multiple=false;
    bool empty() const { return !unknown && !client; }
};
inline auto scanSubscribers(auto const& list) {
    Subscribers<decltype(list.GetAt(0))> result;
    auto size=list.Size();
    for (uint32_t i=0;i<size;++i) {
        auto c=list.GetAt(i);
        if (!c) {result.unknown=true;break;}
        try {
            auto session=c.Session();
            auto status=life(session);
            if (status==GattSessionStatus::Closed) continue;
            if (status!=GattSessionStatus::Active) {result.unknown=true;break;}
            auto device=session.DeviceId();
            auto id=device?device.Id():hstring{};
            if (id.empty()) {result.unknown=true;break;}
            if (result.client) {result.multiple=true;break;}
            result.client=c;
            result.id=id;
        } catch (hresult_error const& e) {
            if (e.code()==RO_E_CLOSED) continue;
            result.unknown=true;
            break;
        }
    }
    return result;
}
inline bool canRefresh(auto const& regular,auto const& boot,unsigned expected,unsigned current) {
    return expected==current && regular.empty() && boot.empty();
}
inline bool canRefresh(auto const& regular,auto const& boot,auto const& keys,
                       unsigned expected,unsigned current) {
    return keys.empty() && canRefresh(regular,boot,expected,current);
}
struct InputRoute {
    nm::hid::Channel mouse=nm::hid::Channel::None;
    bool keyboard=false;
};
// Never infer a mouse session from the keyboard. Include inactive protocol
// channels when deciding if more than one device is subscribed.
inline InputRoute inputRoute(auto const& regular,auto const& boot,auto const& keys,
                             std::optional<uint8_t> mode) {
    using nm::hid::Channel;
    if (regular.multiple || boot.multiple || keys.multiple ||
        (!regular.id.empty() && !boot.id.empty() && regular.id!=boot.id) ||
        (!keys.id.empty() && ((!regular.id.empty() && regular.id!=keys.id) ||
                              (!boot.id.empty() && boot.id!=keys.id))))
        return {Channel::Multiple,false};
    if (regular.unknown || boot.unknown || keys.unknown) return {};
    auto mouse=nm::hid::route(regular.id,boot.id,mode);
    return {mouse,mouse==Channel::Report && !keys.empty()};
}
inline HRESULT notifyError(GattCommunicationStatus status,bool protocol) {
    if (status==GattCommunicationStatus::AccessDenied) return E_ACCESSDENIED;
    if (protocol || status==GattCommunicationStatus::ProtocolError)
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    if (status==GattCommunicationStatus::Unreachable)
        return HRESULT_FROM_WIN32(ERROR_CONNECTION_ABORTED);
    return status==GattCommunicationStatus::Success ? S_OK : E_FAIL;
}

class Server {
    GattServiceProvider hid{nullptr}, battery{nullptr};
    GattLocalCharacteristic info{nullptr}, map{nullptr}, control{nullptr}, input{nullptr}, level{nullptr};
    GattLocalCharacteristic bootInput{nullptr}, protocol{nullptr};
    GattLocalCharacteristic keyInput{nullptr};
    GattLocalDescriptor ref{nullptr}, keyRef{nullptr};
    std::shared_ptr<Events> events{std::make_shared<Events>()};
    bool publishing=false;
    event_token controlToken{}, inputToken{}, adToken{};
    event_token mapToken{}, bootToken{}, writeToken{}, readToken{}, keyToken{};
    Subscribers<GattSubscribedClient> keySubscribers() const {
        if (!keyInput) return {};
        return scanSubscribers(keyInput.SubscribedClients());
    }
    hstring namedId;
    std::wstring cachedName;
    std::chrono::steady_clock::time_point retryLookup{};
    Windows::Foundation::IAsyncOperation<Windows::Devices::Enumeration::DeviceInformation> lookup{nullptr};
    // Resolve only the current subscriber's name. A missing name must not block the mouse.
    void resolve(Peer& current) {
        using namespace Windows::Devices::Enumeration;
        try {
            if (current.id!=namedId) {
                namedId=current.id;
                cachedName.clear();
                lookup=nullptr;
                retryLookup={};
            }
            auto now=std::chrono::steady_clock::now();
            if (!namedId.empty() && cachedName.empty() && !lookup && now>=retryLookup) {
                retryLookup=now+3s;
                lookup=DeviceInformation::CreateFromIdAsync(namedId,
                    single_threaded_vector<hstring>(),DeviceInformationKind::AssociationEndpoint);
            }
            if (lookup && lookup.Status()!=Windows::Foundation::AsyncStatus::Started) {
                auto op=std::exchange(lookup,nullptr);
                auto device=op.GetResults();
                if (device) {
                    auto name=device.Name();
                    for (wchar_t c : name) {
                        if (c>=32 && !(c>=0x202a && c<=0x202e) && !(c>=0x2066 && c<=0x2069))
                            cachedName+=c;
                    }
                }
            }
            current.name=cachedName;
        } catch (...) { lookup=nullptr; }
    }
public:
    Server() = default;
    Server(const Server&)=delete;
    Server& operator=(const Server&)=delete;
    ~Server() {
        if (publishing) {
            try { hid.StopAdvertising(); } catch (...) {}
            try { battery.StopAdvertising(); } catch (...) {}
        }
        if (control) control.WriteRequested(controlToken);
        if (map) map.ReadRequested(mapToken);
        if (protocol) {
            protocol.WriteRequested(writeToken);
            protocol.ReadRequested(readToken);
        }
        if (bootInput) bootInput.SubscribedClientsChanged(bootToken);
        if (keyInput) keyInput.SubscribedClientsChanged(keyToken);
        if (input) input.SubscribedClientsChanged(inputToken);
        if (hid) hid.AdvertisementStatusChanged(adToken);
    }
    void build(nm::hid::Format format=nm::hid::Format::Basic) {
        events->format=format;
        auto a=finish(BluetoothAdapter::GetDefaultAsync());
        if (!a)
            throw hresult_error(HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_AVAILABLE),L"蓝牙适配器暂时不可用");
        if (!a.IsLowEnergySupported() || !a.IsPeripheralRoleSupported())
            throw hresult_error(HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED),L"蓝牙适配器不支持 BLE 外设");
        auto radio=finish(a.GetRadioAsync());
        if (radio && radio.State()==Windows::Devices::Radios::RadioState::Off)
            throw hresult_error(HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_AVAILABLE),L"请先打开 Windows 蓝牙");
        hid=service(0x1812);
        // HID 1.11, no country code, normally connectable.
        info=characteristic(hid,0x2A4A,Prop::Read,std::array<uint8_t,4>{0x11,1,0,2});
        map=characteristic(hid,0x2A4B,Prop::Read);
        mapToken=onRead(map,events,false);
        control=characteristic(hid,0x2A4C,Prop::WriteWithoutResponse);
        controlToken=onWrite(control,events,false);
        std::array<uint8_t,6> neutral{};
        input=characteristic(hid,0x2A4D,Prop::Read|Prop::Notify,
                             std::span<const uint8_t>(neutral).first(nm::hid::wireSize(format,false)));
        auto reference=nm::hid::reference(format);
        ref=reportReference(input,reference);
        auto changed=[e=events](auto const&, auto const&){ ++e->revision; };
        inputToken=input.SubscribedClientsChanged(changed);
        // Append Boot support without reordering the existing Report attributes.
        bootInput=characteristic(hid,0x2A33,Prop::Read|Prop::Notify,std::array<uint8_t,3>{});
        bootToken=bootInput.SubscribedClientsChanged(changed);
        protocol=characteristic(hid,0x2A4E,Prop::Read|Prop::WriteWithoutResponse);
        readToken=onRead(protocol,events,true);
        writeToken=onWrite(protocol,events,true);
        // Append the optional keyboard after the original mouse attributes.
        // It supports Report mode only. Boot mode still routes just the mouse.
        if (format==nm::hid::Format::Combo) {
            static_assert(nm::KeyReport{}.size()==8);
            keyInput=characteristic(hid,0x2A4D,Prop::Read|Prop::Notify,nm::KeyReport{});
            keyRef=reportReference(keyInput,nm::hid::keyboardReference);
            keyToken=keyInput.SubscribedClientsChanged(changed);
            if (keyInput==input || !reportConfigured(keyInput,keyRef,nm::hid::keyboardReference,8))
                throw hresult_error(E_FAIL,L"键盘报告配置校验失败");
        }
        adToken=hid.AdvertisementStatusChanged([e=events](auto const&,auto const& args){
            try { e->adError.store(static_cast<int>(args.Error())); } catch (...) {}
        });
        // A mains-powered desktop represents a continuously powered mouse.
        SYSTEM_POWER_STATUS power{};
        uint8_t charge=100;
        if (GetSystemPowerStatus(&power) && power.BatteryLifePercent<=100)
            charge=power.BatteryLifePercent;
        battery=service(0x180f);
        level=characteristic(battery,0x2a19,Prop::Read,std::array<uint8_t,1>{charge});
        if (!reportConfigured(input,ref,reference,nm::hid::wireSize(format,false)) ||
            control.WriteProtectionLevel()!=encrypted ||
            info.ReadProtectionLevel()!=encrypted || map.ReadProtectionLevel()!=encrypted ||
            level.ReadProtectionLevel()!=encrypted || bootInput.StaticValue().Length()!=3 ||
            bootInput.ReadProtectionLevel()!=encrypted || protocol.ReadProtectionLevel()!=encrypted ||
            protocol.WriteProtectionLevel()!=encrypted ||
            bootInput.CharacteristicProperties()!=(Prop::Read|Prop::Notify) ||
            protocol.CharacteristicProperties()!=(Prop::Read|Prop::WriteWithoutResponse))
            throw hresult_error(E_FAIL,L"HID 配置校验失败");
    }
    static GattServiceProviderAdvertisingParameters parameters() {
        GattServiceProviderAdvertisingParameters p;
        p.IsConnectable(true);
        p.IsDiscoverable(true);
        return p;
    }
    void start() {
        publishing=true;
        hid.StartAdvertising(parameters());
        battery.StartAdvertising();
    }
    bool refresh(unsigned revision) {
        if (!publishing || events->revision.load()!=revision) return false;
        auto p=parameters();
        auto regular=scanSubscribers(input.SubscribedClients());
        auto boot=scanSubscribers(bootInput.SubscribedClients());
        auto keys=keySubscribers();
        if (!canRefresh(regular,boot,keys,revision,events->revision.load())) return false;
        // A host can be discovering the report map before subscribing.
        auto request=events->lastRequest.load();
        if(request && GetTickCount64()-request<2500) return false;
        // Keep all characteristics, descriptors and the battery provider alive.
        // Always restart after a successful Stop, even if a callback raced it.
        hid.StopAdvertising();
        hid.StartAdvertising(p);
        return true;
    }
    Ad advertisement() const { return hid.AdvertisementStatus(); }
    int adError() const { return events->adError.load(); }
    Peer peer() {
        Peer result;
        result.revision=events->revision.load();
        auto regular=scanSubscribers(input.SubscribedClients());
        auto boot=scanSubscribers(bootInput.SubscribedClients());
        auto keys=keySubscribers();
        auto id=regular.empty()?boot.id:regular.id;
        if (id.empty() && !namedId.empty()) events->state(namedId);
        auto state=events->state(id);
        auto route=inputRoute(regular,boot,keys,state.mode);
        if (route.mouse==nm::hid::Channel::Multiple) result.stage=Stage::Multiple;
        else if (route.mouse!=nm::hid::Channel::None) {
            result.boot=route.mouse==nm::hid::Channel::Boot;
            result.dual=!regular.empty() && !boot.empty();
            result.mapReads=state.progress.reads;
            result.stage=state.suspended?Stage::Suspended:Stage::Ready;
            result.id=id;
            result.client=result.boot ? boot.client : regular.client;
            result.keyboard=route.keyboard && !state.suspended;
            if (result.keyboard) result.keyboardClient=keys.client;
        }
        resolve(result);
        return result;
    }
    bool valid(Peer const& peer) const {
        return peer.client && peer.stage==Stage::Ready && peer.revision==events->revision.load();
    }
    std::optional<unsigned> notifyKeyboard(Peer const& peer,nm::KeyReport const& keys) const {
        const bool releasing=keys==nm::KeyReport{};
        const auto stale=[] { throw hresult_error(E_ABORT,L"键盘订阅已变化，已停止发送"); };
        if (!keyInput || !peer.keyboard || !peer.keyboardClient || peer.id.empty()) stale();
        // The captured peer owns the exact subscribed client to which a key
        // went down. Never replace it with a new subscriber on reconnect.
        auto session=peer.keyboardClient.Session();
        if (life(session)!=GattSessionStatus::Active || session.DeviceId().Id()!=peer.id) stale();
        auto subscribed=keySubscribers();
        if (subscribed.unknown || subscribed.multiple || subscribed.id!=peer.id) stale();
        if (!releasing) {
            auto regular=scanSubscribers(input.SubscribedClients());
            auto boot=scanSubscribers(bootInput.SubscribedClients());
            auto state=events->state(peer.id);
            if (state.suspended || !inputRoute(regular,boot,subscribed,state.mode).keyboard ||
                !valid(peer)) stale();
        }
        auto result=finish(keyInput.NotifyValueAsync(bytes(keys),peer.keyboardClient),700ms);
        if (auto error=notifyError(result.Status(),bool(result.ProtocolError()));FAILED(error))
            throw hresult_error(error,L"Windows 未能发送键盘报告");
        auto receiver=result.SubscribedClient();
        if (!receiver || receiver.Session().DeviceId().Id()!=peer.id)
            throw hresult_error(E_FAIL,L"返回的键盘订阅设备不一致");
        if (!releasing && !valid(peer)) stale();
        if (auto detailed=result.try_as<IGattClientNotificationResult2>()) return detailed.BytesSent();
        return {};
    }
    std::optional<unsigned> notify(Peer const& peer, Report const& r, bool probeOnly) const {
        auto const& ch=peer.boot?bootInput:input;
        auto value=reportBytes(r,events->format,peer.boot);
        GattClientNotificationResult result{nullptr};
        if (!probeOnly || keyInput) {
            // Real input, button-up and the X probe always use the selected client.
            result=finish(ch.NotifyValueAsync(value,peer.client),700ms);
        } else {
            // Compare the one-argument API on the synthetic Y leg ONLY. Recheck
            // the list, session and generation immediately before and after send.
            auto clients=ch.SubscribedClients();
            auto selected=scanSubscribers(clients);
            bool same=!selected.unknown && !selected.multiple && selected.id==peer.id;
            if (!nm::hid::allowProbe(r,same?1u:0u,same,valid(peer)))
                throw hresult_error(E_ABORT,L"设备订阅已变化，已中止指针测试");
            if (clients.Size()==1) {
                auto results=finish(ch.NotifyValueAsync(value),700ms);
                if (results.Size()!=1) throw hresult_error(E_ABORT,L"测试过程中订阅设备已变化");
                result=results.GetAt(0);
            } else {
                // Never broadcast if the raw list still includes a closed link.
                result=finish(ch.NotifyValueAsync(value,peer.client),700ms);
            }
            if (!valid(peer))
                throw hresult_error(E_ABORT,L"测试过程中订阅设备已变化");
        }
        if (auto error=notifyError(result.Status(),bool(result.ProtocolError()));FAILED(error))
            throw hresult_error(error,L"Windows 未能发送蓝牙通知");
        auto receiver=result.SubscribedClient();
        if (!receiver || receiver.Session().DeviceId().Id()!=peer.id)
            throw hresult_error(E_FAIL,L"返回的鼠标订阅设备不一致");
        if (auto detailed=result.try_as<IGattClientNotificationResult2>()) return detailed.BytesSent();
        return {};
    }
};
}
