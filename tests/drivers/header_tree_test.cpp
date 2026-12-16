#include "console.hpp"
#include "header_config.hpp"
#include <cassert>
#include <cstdio>
#include <vector>

using namespace pectin;
int main(int argc,char **argv) {
    assert(argc==6);
    for (int i=1;i<argc;++i) {
        auto *f=fopen(argv[i],"rb");
        assert(f);
        std::vector<uint8_t> bytes(1<<20);
        size_t len=fread(bytes.data(),1,bytes.size(),f);
        fclose(f);
        firmware::Tree t(bytes.data(),len);
        const auto route=console::select(t);
        const auto c=header::discover(t,route==console::Route::header);
        assert(c.valid && c.busClock==200000000 && c.interruptMap);
        assert(route==(i==3 ? console::Route::header : console::Route::debug));
        if (i==1) {
            assert(!c.uarts && !c.i2cHz && !c.spiHz[0] && c.reserved==3);
        } else {
            assert(c.i2cHz==100000);
            if (i==4) {
                assert(c.conflict==(3u<<8) && !c.spiHz[0] && !c.spiHz[1] && c.uarts==1);
            } else {
                assert(c.spiHz[0]==125000000 && c.spiHz[1]==125000000);
                assert(!c.conflict && c.reserved==0xcf8f && c.uarts==(i==2 ? 1 : 0));
            }
        }
    }
}
