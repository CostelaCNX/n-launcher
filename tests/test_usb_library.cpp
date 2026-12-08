// SPDX-License-Identifier: GPL-2.0-or-later
#include "nx2link/usb_library.hpp"
#include <cassert>
#include <cstring>
#include <iostream>
#include <map>
#include <stdexcept>

namespace fs=std::filesystem;
struct Fake: nx2link::UsbReader {
    std::map<std::string,std::vector<nx2link::UsbEntry>> dirs;
    std::map<std::string,std::string> files;
    bool fail{};size_t largest{},reads{},fail_after{SIZE_MAX};
    std::vector<nx2link::UsbEntry> list(const std::string& p)override{return dirs.at(p);}
    void read(const std::string& p,uint64_t at,void* out,size_t n)override{
        largest=std::max(largest,n);if(fail||reads++>=fail_after)throw std::runtime_error("removed");
        const auto& s=files.at(p);if(at>s.size()||n>s.size()-at)throw std::runtime_error("short");std::memcpy(out,s.data()+at,n);
    }
    void file(const std::string& parent,const std::string& name,std::string data){dirs[parent].push_back({name,false,data.size()});files[parent+"/"+name]=std::move(data);}
};
template<class F>void rejects(F fn){bool bad=false;try{fn();}catch(const std::exception&){bad=true;}assert(bad);}
int main(int argc,char** argv){
    assert(argc==2);const fs::path sd=argv[1];fs::create_directories(sd);
    Fake usb;usb.dirs["/"]={{"Synthetic",true,0},{"..",true,0},{"",true,0}};
    usb.dirs["/Synthetic"]={{"exefs",true,0},{"romfs.bin",true,0}};
    usb.dirs["/Synthetic/romfs.bin"]={{"00",false,7},{"01",false,11}};
    usb.file("/Synthetic","info.txt","title_id=0100000000001000\nkind=1\naspace=3\ntitle=Synthetic USB\n");
    usb.file("/Synthetic/exefs","main",std::string(200000,'M'));
    usb.file("/Synthetic/exefs","main.npdm",std::string(128,'N'));
    auto games=nx2link::scan_usb(usb,sd/"scan",{});assert(games.size()==1&&games[0].size==18&&games[0].info.title=="Synthetic USB");
    const auto home=sd/"game";
    nx2link::stage_usb(usb,games[0].path,home,{});assert(fs::file_size(home/"exefs/main")==200000);assert(!fs::exists(home/"romfs.bin"));assert(usb.largest<=65536);
    rejects([&]{nx2link::stage_usb(usb,"/Synthetic",home,[]{return true;});});assert(fs::file_size(home/"exefs/main")==200000);
    usb.fail=true;rejects([&]{nx2link::stage_usb(usb,"/Synthetic",home,{});});usb.fail=false;assert(fs::exists(home/"exefs/main"));
    usb.fail_after=usb.reads+2;rejects([&]{nx2link::stage_usb(usb,"/Synthetic",home,{});});usb.fail_after=SIZE_MAX;
    assert(fs::file_size(home/"exefs/main")==200000&&!fs::exists(sd/"game.partial"));
    unsigned checks=0;rejects([&]{nx2link::stage_usb(usb,"/Synthetic",home,[&]{return ++checks>3;});});
    assert(fs::file_size(home/"exefs/main")==200000&&!fs::exists(sd/"game.partial"));
    nx2link::stage_usb(usb,"/Synthetic",home,{});assert(!fs::exists(sd/"game.previous"));
    usb.dirs["/Synthetic/romfs.bin"][1].name="02";rejects([&]{nx2link::scan_usb(usb,sd/"gap",{});});usb.dirs["/Synthetic/romfs.bin"][1].name="01";
    usb.dirs["/Synthetic/romfs.bin"][1].size=0;rejects([&]{nx2link::scan_usb(usb,sd/"empty",{});});usb.dirs["/Synthetic/romfs.bin"][1].size=11;
    usb.dirs["/Synthetic"][1]={"romfs.bin",false,20};games=nx2link::scan_usb(usb,sd/"single",{});assert(games[0].size==20);
    usb.dirs["/Synthetic/exefs"].push_back({"../escape",false,1});rejects([&]{nx2link::stage_usb(usb,"/Synthetic",home,{});});assert(!fs::exists(sd/"escape"));
    for(const auto* path:{"/../x","/x/../y","/x;image=bad","usb:/x","/x\\y","/x\ny","/x/","/"})assert(!nx2link::valid_usb_path(path));
    assert(nx2link::valid_usb_path("/games/Synthetic USB"));
    // Simulate power loss after old code was renamed aside.
    fs::rename(home,sd/"game.previous");usb.dirs["/Synthetic/exefs"].pop_back();nx2link::stage_usb(usb,"/Synthetic",home,{});assert(fs::exists(home/"exefs/main"));
    std::cout<<"PASS USB: scan, single/split images, streaming code, cancellation, removal, gaps, empty parts, unsafe paths, replacement, recovery\n";
}
