// SPDX-License-Identifier: GPL-2.0-or-later
#include "usb_switch.hpp"
#include "lfs/lfs_run.h"
#include "usb/usbms.h"
#include "usb/usb_output.h"
#include <memory>
#include <cstdio>
#include <stdexcept>

namespace nlauncher {
namespace {
Result open_service(Service* out){return smGetService(out,"usb:hs");}
class Reader final:public nx2link::UsbReader {
public:
    Reader(){
        if(!lfs_hen_reads_usb())throw std::runtime_error("USB requires the nx2 kaiHEN USB fork: both hen/main and ro/main, then restart and reactivate kaiHEN. See docs/USB.md.");
        if(usbms_open(open_service,nullptr,3000)||usbms_attach(0x1000,4)||usbms_mount()) {
            const std::string why=usbms_error();usbms_close();throw std::runtime_error("USB: "+why+". Reconnect a FAT32/exFAT drive and press X.");
        }
    }
    ~Reader(){usbms_close();} // HEN must acquire the drive after the menu lets it go.
    std::vector<nx2link::UsbEntry> list(const std::string& path)override {
        std::vector<nx2link::UsbEntry> out;
        if(usbms_list(path.c_str(),[](const char* name,int dir,u64 size,void* ctx){
            auto& entries=*static_cast<std::vector<nx2link::UsbEntry>*>(ctx);
            if(entries.size()<8192)entries.push_back({name,dir!=0,size});
        },&out)<0)throw std::runtime_error(std::string("USB listing: ")+usbms_error());
        if(out.size()>=8192)throw std::runtime_error("USB: too many directory entries");
        return out;
    }
    void read(const std::string& path,uint64_t at,void* out,size_t n)override {
        u64 size=0;auto* file=usbms_file_open(path.c_str(),&size);
        if(!file)throw std::runtime_error(std::string("USB open: ")+usbms_error());
        const bool ok=at<=size&&n<=size-at&&usbms_file_read(file,at,out,n)==0;
        usbms_file_close(file);if(!ok)throw std::runtime_error("USB short read: drive removed or changed");
    }
};
}
std::vector<Flow::Game> scan_usb_games(const nx2link::UsbCancel& cancel){
    Reader usb;const auto found=nx2link::scan_usb(usb,Flow::OnCard(std::string(Flow::kHome)+"/usb-scan"),cancel);
    std::vector<Flow::Game> games;
    for(const auto& f:found){
        Flow::Game g;char id[17];std::snprintf(id,sizeof id,"%016llx",static_cast<unsigned long long>(f.info.title_id));
        g.id=id;g.title_id=f.info.title_id;g.title=f.info.title.empty()?f.path:f.info.title;
        g.publisher=f.info.publisher;g.version=f.info.version;g.usb_path=f.path;g.file=f.path;g.size=f.size;g.is_switch1=true;g.format="usb";
        games.push_back(std::move(g));
    }
    return games;
}
nx2link::Sw1ExtractInfo prepare_usb_game(const std::string& path,const std::string& home,const nx2link::UsbCancel& cancel){
    Reader usb;return nx2link::stage_usb(usb,path,std::filesystem::u8path(home),cancel);
}
std::string extract_usb_game(const std::string& source,const std::string& title_id,
                            const std::string& update,const nx2link::Sw1Progress& progress,
                            const nx2link::UsbCancel& cancel){
    if(title_id.size()!=16)throw std::runtime_error("USB: rescan the SD library to identify the title first");
    for(char c:title_id)if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))throw std::runtime_error("USB: invalid Title ID");
    const nx2link::Input input{std::filesystem::u8path(Flow::OnCard(source))};
    nx2link::KeySet keys;
    const bool nup=nx2link::detect_container_kind(source)==nx2link::ContainerKind::Nup;
    std::string keypath,error;
    if(!nup&&!nx2link::load_default_prod_keys("sdmc:",keys,keypath,error))throw std::runtime_error(error);
    std::unique_ptr<nx2link::Input> upd;
    if(!nup&&!update.empty())upd=std::make_unique<nx2link::Input>(std::filesystem::u8path(Flow::OnCard(update)));
    if(usbms_open(open_service,nullptr,3000)||usbms_attach(0x1000,4)||usbms_mount()){
        const std::string why=usbms_error();usbms_close();throw std::runtime_error("USB: "+why);
    }
    struct Session {~Session(){usb_output_end();usbms_close();}} session;
    if(usb_output_begin(title_id.c_str(),armGetSystemTick())!=0)throw std::runtime_error(usbms_error());
    auto report=[&](const std::string& step,double fraction){
        if(cancel&&cancel())throw std::runtime_error("USB extraction canceled; source preserved. Partial output stays hidden.");
        if(progress)progress("USB: "+step,fraction);
    };
    report("Preparing destination",0);
    nx2link::Sw1ExtractInfo info;
    const auto stage=std::filesystem::u8path(usb_output_stage());
    const bool ok=nup?nx2link::extract_nup_for_layered(input,stage,info,report,error,true)
                     :nx2link::extract_sw1_for_layered(input,keys,stage,info,report,error,upd.get(),true);
    if(!ok)throw std::runtime_error("USB: "+(error.empty()?std::string("extraction failed"):error)+". Incomplete output was not published; source preserved.");
    char actual[17];std::snprintf(actual,sizeof actual,"%016llx",static_cast<unsigned long long>(info.title_id));
    if(title_id!=actual)throw std::runtime_error("USB: source Title ID changed; output was not published");
    // Confirm that the exported layout can actually be consumed by the USB library.
    if(!std::filesystem::is_regular_file(stage/"exefs/main") ||
       !std::filesystem::is_regular_file(stage/"exefs/main.npdm"))
        throw std::runtime_error("USB: incomplete ExeFS; output was not published");
    const nx2link::Input romfs{stage/"romfs.bin"};
    if(romfs.size()<8)throw std::runtime_error("USB: empty RomFS; output was not published");
    const auto head=romfs.read(0,8);
    uint64_t header=0;for(unsigned i=0;i<8;++i)header|=uint64_t(head[i])<<(i*8);
    if(header!=0x50 && header!=0x200)throw std::runtime_error("USB: invalid RomFS header; output was not published");
    report("Finishing and synchronizing the drive",0.99);
    if(usb_output_publish()!=0)throw std::runtime_error(usbms_error());
    if(usb_output_end()!=0)throw std::runtime_error("USB: final synchronization not confirmed; rescan the drive before retrying");
    return "/n-launcher/"+title_id;
}
}
