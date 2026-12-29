#include "ipc.h"
#include <cassert>
#include <cstdio>
#include <filesystem>
using namespace nm;
int wmain() {
    namespace fs=std::filesystem;
    const auto dir=fs::temp_directory_path()/(L"NekoMouse-offline-"+std::to_wstring(GetCurrentProcessId())+
        L"-"+std::to_wstring(GetTickCount64()));
    if(!fs::create_directory(dir)) return 2;
    Link page,app;
    assert(!app.open(dir.wstring(),false));
    assert(page.open(dir.wstring(),true) && page.status()==Stage::Offline && !page.info().online);
    assert(app.open(dir.wstring(),false) && app.workerAlive());
    assert(app.speed()==1 && app.side()==0 && !app.reverse() && !app.format() && !app.keyboard());
    page.settings(1,true);
    page.side(1);
    page.keyboard(true);
    for(int i=0;i<4;++i) {
        page.format(i);
        assert(app.speed()==1 && app.reverse() && app.side()==1 && app.format()==i && app.keyboard());
    }
    page.settings(2,true);page.side(2);
    assert(app.keyboard());
    page.keyboard(false);
    assert(!app.keyboard());
    assert(app.format()==3 && app.reverse() && app.side()==2 && app.speed()==2);
    Info info{true,false,true,false,false,3,40,0,17,8,13,2,0,L"Test phone"};
    info.recoveries=4;
    app.publishInfo(info);
    app.publish(Stage::Ready);
    assert(page.status()==Stage::Ready && page.info()==info);
    assert(!page.info().revision);
    info.revision=helperRevision;
    info.recoveries=65535;
    info.notice=4;
    for(unsigned bits=0;bits<8;++bits) {
        info.keyboard=(bits&1)!=0;
        info.typing=(bits&2)!=0;
        info.keyboardCapable=(bits&4)!=0;
        app.publishInfo(info);
        assert(page.info()==info);
    }
    for(auto c:{Command::Grab,Command::LoginOn,Command::LoginOff,Command::Quit,Command::Reposition}) {
        assert(page.send(c) && !page.send(Command::Start));
        assert(app.take()==c && app.take()==Command::None);
    }
    info.target=std::wstring(46,L'a')+L"\U0001f43e";
    app.publishInfo(info);
    assert(page.info().target==std::wstring(46,L'a'));
    assert(page.send(Command::Grab) && page.send(Command::Stop) && app.take()==Command::Stop);
    app.close();
    assert(page.status()==Stage::Offline && !page.info().online && page.info().target.empty());
    assert(!page.info().typing && !page.info().keyboardCapable);
    page.keyboard(true);
    page.close();
    assert(fs::file_size(dir/L"mouse-v1.dat")==32 && fs::file_size(dir/L"mouse-view-v1.dat")==144);
    assert(page.open(dir.wstring(),true) && page.reverse() && page.speed()==2 && page.side()==2 && page.format()==3);
    assert(page.keyboard());
    page.close();
    fs::remove(dir/L"mouse-v1.dat");fs::remove(dir/L"mouse-view-v1.dat");fs::remove(dir);
    std::puts("PASS isolated plugin/background handshake, preferences, stop priority, statistics and clean exit");
}
