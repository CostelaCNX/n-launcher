// SPDX-License-Identifier: GPL-2.0-or-later
#include "nx2link/usb_library.hpp"
#include <algorithm>
#include <fstream>
#include <cstdio>
#include <stdexcept>

namespace nx2link {
namespace fs = std::filesystem;
namespace {
void check(const UsbCancel& cancel) { if(cancel && cancel()) throw std::runtime_error("USB: operation canceled"); }
// Close the directory handle before removing children (Horizon SD filesystem).
void remove_stage(const fs::path& path) {
    if(!fs::exists(path))return;
    std::vector<fs::path> children;
    if(fs::is_directory(path)) {
        {for(const auto& e:fs::directory_iterator(path))children.push_back(e.path());}
        for(const auto& child:children)remove_stage(child);
    }
    fs::remove(path);
}
bool safe_name(const std::string& s) {
    return !s.empty() && s!="." && s!=".." && s.find_first_of("/\\:;#=\r\n\t")==std::string::npos &&
        std::none_of(s.begin(),s.end(),[](unsigned char c){return c<32;});
}
const UsbEntry* find(const std::vector<UsbEntry>& list, const std::string& name) {
    auto it=std::find_if(list.begin(),list.end(),[&](const UsbEntry& e){return e.name==name;});
    return it==list.end()?nullptr:&*it;
}
void copy(UsbReader& usb, const std::string& source, const fs::path& target, uint64_t size, const UsbCancel& cancel) {
    std::ofstream out(target,std::ios::binary|std::ios::trunc);
    if(!out)throw std::runtime_error("USB: cannot create SD staging file");
    std::vector<char> buffer(65536);
    for(uint64_t at=0;at<size;) {
        check(cancel);const auto n=size_t(std::min<uint64_t>(buffer.size(),size-at));
        usb.read(source,at,buffer.data(),n);out.write(buffer.data(),std::streamsize(n));
        if(!out)throw std::runtime_error("USB: SD write failed");
        at+=n;
    }
    out.close();if(!out)throw std::runtime_error("USB: SD close failed");
}
uint64_t image_size(UsbReader& usb, const std::string& home, const UsbEntry& image) {
    if(!image.directory) { if(!image.size)throw std::runtime_error("USB: empty RomFS"); return image.size; }
    const auto parts=usb.list(home+"/romfs.bin");uint64_t size=0;unsigned count=0;
    for(const auto& p:parts)if(p.name.size()==2 && p.name[0]>='0'&&p.name[0]<='9'&&p.name[1]>='0'&&p.name[1]<='9')++count;
    if(!count||count>64)throw std::runtime_error("USB: invalid split RomFS part count");
    for(unsigned i=0;i<count;++i) {
        char name[4];std::snprintf(name,sizeof name,"%02u",i);
        const auto* p=find(parts,name);
        if(!p||p->directory||!p->size||p->size>UINT64_MAX-size)throw std::runtime_error("USB: missing/empty RomFS part");
        size+=p->size;
    }
    return size;
}
Sw1ExtractInfo metadata(UsbReader& usb, const std::string& path, const fs::path& stage, const UsbCancel& cancel, bool code) {
    fs::create_directories(stage/"exefs");
    const auto root=usb.list(path), exefs=usb.list(path+"/exefs");
    auto* main=find(exefs,"main");auto* npdm=find(exefs,"main.npdm");auto* info=find(root,"info.txt");auto* romfs=find(root,"romfs.bin");
    if(!main||main->directory||!main->size||!npdm||npdm->directory||npdm->size>1048576||!info||info->directory||info->size>65536||!romfs)
        throw std::runtime_error("USB: expected exefs/main, main.npdm, info.txt and romfs.bin");
    image_size(usb,path,*romfs);
    copy(usb,path+"/info.txt",stage/"info.txt",info->size,cancel);
    if(code) {
        uint64_t total=0;
        if(exefs.size()>128)throw std::runtime_error("USB: too many ExeFS entries");
        for(const auto& e:exefs) {
            if(e.directory||!safe_name(e.name)||e.size>(512ull<<20)||e.size>(1024ull<<20)-total)throw std::runtime_error("USB: invalid/oversized ExeFS");
            total+=e.size;copy(usb,path+"/exefs/"+e.name,stage/"exefs"/fs::u8path(e.name),e.size,cancel);
        }
    } else copy(usb,path+"/exefs/main.npdm",stage/"exefs/main.npdm",npdm->size,cancel);
    Sw1ExtractInfo out;
    if(!read_extracted_sw1_info(stage,out) || (out.kind!=1&&out.kind!=2&&out.kind!=4))throw std::runtime_error("USB: invalid game metadata");
    return out;
}
}
bool valid_usb_path(const std::string& path) {
    if(path.size()<2||path.size()>220||path[0]!='/'||path.back()=='/')return false;
    size_t at=1;
    while(at<path.size()) {const auto end=path.find('/',at);if(!safe_name(path.substr(at,end-at)))return false;if(end==std::string::npos)break;at=end+1;}
    return true;
}
std::vector<UsbGame> scan_usb(UsbReader& usb, const fs::path& scratch, const UsbCancel& cancel) {
    std::vector<std::pair<std::string,unsigned>> todo{{"",0}};std::vector<UsbGame> games;unsigned visited=0;
    while(!todo.empty()) {
        check(cancel);if(++visited>4096)throw std::runtime_error("USB: directory scan limit exceeded");
        const auto [path,depth]=todo.back();todo.pop_back();const auto entries=usb.list(path.empty()?"/":path);
        if(!path.empty() && find(entries,"exefs") && find(entries,"romfs.bin")) {
            if(games.size()>=300)throw std::runtime_error("USB: game limit exceeded");
            auto stage=scratch/std::to_string(games.size());
            // Scratch is dedicated to this scan; no game code/saves are stored here.
            fs::create_directories(stage);
            auto info=metadata(usb,path,stage,cancel,false);
            games.push_back({path,std::move(info),image_size(usb,path,*find(entries,"romfs.bin"))});
            continue;
        }
        if(depth<4)for(const auto& e:entries)if(e.directory && safe_name(e.name) && e.name[0]!='.' && e.name!="System Volume Information") {
            if(todo.size()+visited>=4096)throw std::runtime_error("USB: directory scan limit exceeded");
            auto next=path+"/"+e.name;if(valid_usb_path(next))todo.push_back({next,depth+1});
        }
    }
    return games;
}
Sw1ExtractInfo stage_usb(UsbReader& usb, const std::string& path, const fs::path& home, const UsbCancel& cancel) {
    if(!valid_usb_path(path))throw std::runtime_error("USB: unsafe image path");
    auto stage=home;stage+=".partial";auto backup=home;backup+=".previous";
    // An interrupted publication is recovered before any new copy.
    if(!fs::exists(home)&&fs::exists(backup))fs::rename(backup,home);
    remove_stage(stage);remove_stage(backup);
    fs::create_directories(stage);
    Sw1ExtractInfo info;
    try{info=metadata(usb,path,stage,cancel,true);check(cancel);}
    catch(...){try{remove_stage(stage);}catch(...){}throw;}
    const bool old=fs::exists(home);if(old)fs::rename(home,backup);
    try{fs::rename(stage,home);}catch(...){if(old)fs::rename(backup,home);throw;}
    remove_stage(backup);
    return info;
}
}
