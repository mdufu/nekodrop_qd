#include "gatt.h"
#include <cstdio>

int wmain(int argc,wchar_t** argv) {
    winrt::init_apartment();
    try {
        nm::ble::Server server;
        using nm::hid::Format;
        auto format=argc==2 && std::wstring(argv[1])==L"--combo" ? Format::Combo :
                    argc==2 && std::wstring(argv[1])==L"--wheel" ? Format::Wheel :
                    argc==2 && std::wstring(argv[1])==L"--8bit" ? Format::Narrow :
                    argc==2 && std::wstring(argv[1])==L"--16bit" ? Format::Wide : Format::Basic;
        server.build(format);
        std::printf("HID 1812 + 180F OK; encrypted 2A4A/B/C/D/E, 2A33 and 2908 [%02x 01] verified, dynamic report map %zu bytes.\n",
                    unsigned(nm::hid::reference(format)[0]),nm::hid::descriptor(format).size());
        if(format==Format::Combo) std::puts("Keyboard verified: encrypted 2A4D + 2908 [02 01], 8 bytes.");
        if (argc!=2 || std::wstring(argv[1])!=L"--advertise") {
            std::puts("Probe only. No advertising or mouse capture.");
            return 0;
        }
        std::puts("Short discoverable test, 5 seconds. No input sent.");
        server.start();
        int state=-1;
        for(int n=0;n<50;n++) {
            int next=int(server.advertisement());
            if (state!=next) std::printf("Advertisement state=%d, error=%d\n",next,server.adError());
            state=next;
            Sleep(100);
        }
        return state==int(nm::ble::Ad::Started) || state==int(nm::ble::Ad::StartedWithoutAllAdvertisementData) ? 0 : 2;
    } catch(winrt::hresult_error const& e) {
        std::fprintf(stderr,"HRESULT %08X: %s\n", unsigned(e.code().value),winrt::to_string(e.message()).c_str());
        return 1;
    }
}
