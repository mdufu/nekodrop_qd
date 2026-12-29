#include "taskbar.h"
#include <cassert>
#include <cstdio>
#include <string_view>

int main(int argc,char** argv) {
    using namespace nm::taskbar;
    Refresh r;
    assert(!r.pending() && !r.due(0));
    r.changed(100); // device arrives
    assert(r.delay(200)==900 && !r.due(1099));
    r.changed(1099); // Windows positions the virtual monitor
    assert(!r.due(1100) && r.delay(1100)==999);
    assert(r.due(2099) && !r.due(2100));
    r.changed(2500); // disconnect before the second pass
    assert(!r.due(3499) && r.due(3500));
    assert(!r.due(5499) && r.due(5500) && !r.pending());
    assert(!r.due(8600));
    r.changed(9000);
    assert(r.due(14000) && !r.pending()); // don't replay a backlog on resume
    puts("Taskbar delay, coalescing, reconnect and bounded retries passed.");
    if(argc==2 && std::string_view(argv[1])=="--notify") {
        if(!notify()) {puts("No matching TranslucentTB target or notification failed.");return 1;}
        puts("Display update posted to TranslucentTB (tpxxn).");
    }
}
