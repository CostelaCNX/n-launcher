// SPDX-License-Identifier: GPL-2.0-or-later
// N Launcher frontend. Uses the nx2-flow/Toronja software canvas; upstream notices are preserved.
#include "gui.hpp"
#include "images.h"
#include "nx2link/sw1_container.hpp"
#include "nx2link/version.hpp"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <stdexcept>

namespace nlauncher {
using namespace SwitchFrontend::Ui;
namespace {
const u32 bg=MakeColor(12,17,25),panel=MakeColor(22,29,40),line=MakeColor(43,54,70);
const u32 white=MakeColor(238,244,250),muted=MakeColor(144,162,184),accent=MakeColor(80,226,184);
void image(Canvas& c,const Image& i,int x,int y,int w,int h){
    if(i.Empty())return;
    for(int dy=0;dy<h;++dy)for(int dx=0;dx<w;++dx)
        c.Data()[(y+dy)*c.Width()+x+dx]=i.px[(dy*i.h/h)*i.w+dx*i.w/w];
}
Flow::Settings game_settings(const Flow::Game& game){
    auto path=game.Folder()+"/game.cfg";auto file=std::filesystem::u8path(Flow::OnCard(path));auto backup=file;backup+=".profile-backup";
    if(!std::filesystem::exists(file)&&std::filesystem::exists(backup))std::filesystem::rename(backup,file);
    return Flow::ReadSettings(path);
}
void save_memory(const Flow::Game& game,const nx2link::MemoryProfile& memory){
    auto path=game.Folder()+"/game.cfg";auto cfg=game_settings(game);cfg["memory"]=memory.game_mb?std::to_string(memory.game_mb):"";cfg["room"]=memory.loader_mb?std::to_string(memory.loader_mb):"";
    auto expected=cfg;for(auto it=expected.begin();it!=expected.end();)if(it->second.empty())it=expected.erase(it);else ++it;
    auto stage=path+".profile-part";
    if(!Flow::WriteSettings(stage,cfg)||Flow::ReadSettings(stage)!=expected)throw std::runtime_error("Não foi possível conferir o perfil gravado");
    auto file=std::filesystem::u8path(Flow::OnCard(path)),temporary=std::filesystem::u8path(Flow::OnCard(stage));auto backup=file;backup+=".profile-backup";
    bool existed=std::filesystem::exists(file);if(existed){std::filesystem::remove(backup);std::filesystem::rename(file,backup);}
    try{std::filesystem::rename(temporary,file);}catch(...){if(existed)std::filesystem::rename(backup,file);throw;}
    std::error_code ec;std::filesystem::remove(backup,ec);
    auto told_path=std::filesystem::u8path(Flow::OnCard(game.Folder()+"/told"));
    if(memory.game_mb){
        std::ofstream tf(told_path,std::ios::binary|std::ios::trunc);
        if(tf)tf<<memory.game_mb<<"\n";
    }else{
        std::filesystem::remove(told_path,ec);
    }
}
std::string parent(std::string p){auto n=p.find_last_of('/');return n==0?"/":p.substr(0,n);}
bool sw1_extracted(const Flow::Game& g){return !g.id.empty()&&Flow::Exists(g.Folder()+"/game/info.txt");}
std::string effective_update(const Flow::Game& g){
    if(!g.id.empty()){
        auto cfg=game_settings(g);
        if(cfg["update_path"]=="off")return {};
        if(!cfg["update_path"].empty()&&Flow::Exists(cfg["update_path"]))return cfg["update_path"];
    }
    return g.update_path;
}
bool update_is_disabled(const Flow::Game& g){
    return !g.id.empty()&&game_settings(g)["update_path"]=="off";
}
std::string basename_of(const std::string& p){auto n=p.find_last_of('/');return n==std::string::npos?p:p.substr(n+1);}
struct GameLangOption { const char* code; const char* pt; const char* en; };
constexpr GameLangOption kGameLangs[]={
    {"","Sistema (padrão)","System (default)"},
    {"pt-BR","Português (BR)","Portuguese (BR)"},
    {"es-419","Español (LatAm)","Spanish (LatAm)"},
    {"es","Español (ES)","Spanish (ES)"},
    {"en-US","English (US)","English (US)"},
    {"en-GB","English (UK)","English (UK)"},
    {"fr","Français (FR)","French (FR)"},
    {"fr-CA","Français (CA)","French (CA)"},
    {"de","Deutsch","German"},
    {"it","Italiano","Italian"},
    {"nl","Nederlands","Dutch"},
    {"ru","Russian (ru)","Russian (ru)"},
    {"ja","Japanese (ja)","Japanese (ja)"},
    {"ko","Korean (ko)","Korean (ko)"},
    {"zh-Hans","Chinese Simp.","Chinese Simp."},
    {"zh-Hant","Chinese Trad.","Chinese Trad."}
};
constexpr int kGameLangCount=int(sizeof(kGameLangs)/sizeof(kGameLangs[0]));
int find_game_lang(const std::string& code){
    for(int i=0;i<kGameLangCount;++i)if(code==kGameLangs[i].code)return i;
    return 0;
}
bool remove_tree_safe(const std::filesystem::path& p,std::string& err,int depth=0){
    if(depth>32){err="Directory too deep";return false;}
    std::error_code ec;
    if(!std::filesystem::exists(p,ec))return true;
    if(std::filesystem::is_directory(p,ec)){
        std::vector<std::filesystem::path> children;
        {
            std::filesystem::directory_iterator it(p,ec);
            if(ec){err=ec.message();return false;}
            for(;it!=std::filesystem::directory_iterator();it.increment(ec)){
                if(ec){err=ec.message();return false;}
                children.push_back(it->path());
            }
        }
        // Directory handle must be closed before unlinking children on Horizon OS sdmc:.
        for(const auto& ch:children){
            if(!remove_tree_safe(ch,err,depth+1))return false;
        }
    }
    std::filesystem::remove(p,ec);
    if(ec){
        std::error_code ec2;
        if(std::filesystem::exists(p,ec2)){err=ec.message();return false;}
    }
    return true;
}
}
void Menu::text(Canvas& c,int x,int y,std::string_view s,int size,u32 color){font.Draw(c,x,y,s,size,color?color:white);}
std::string Menu::fit(std::string s,int width,int size){
    if(font.Measure(s,size)<=width)return s;
    while(!s.empty()&&font.Measure(s+"…",size)>width){auto pos=s.size()-1;while(pos>0&&(static_cast<unsigned char>(s[pos])&0xc0)==0x80)--pos;s.resize(pos);}
    return s+"…";
}
void Menu::save(){auto cfg=Flow::ReadSettings(Flow::kMenuCfg);cfg["games"]=folder;Flow::WriteSettings(Flow::kMenuCfg,cfg);}
void Menu::scan(){
    games=source_usb?usb_games:Flow::ScanGames(folder);
    for(auto& g:games){
        if(!g.is_switch1&&g.format=="nup"&&!g.id.empty()&&Flow::ReadSettings(g.Folder()+"/game.cfg")["force_lfs"]=="1")
            g.is_switch1=true;
    }
    if(!source_usb && library_filter==1){
        games.erase(std::remove_if(games.begin(),games.end(),[](const Flow::Game& g){return g.path.empty();}),games.end());
    }else if(!source_usb && library_filter==2){
        games.erase(std::remove_if(games.begin(),games.end(),[](const Flow::Game& g){return !g.is_switch1||!sw1_extracted(g);}),games.end());
    }
    selected=std::min(selected,std::max(0,int(games.size())-1));
    icons.clear();
}
std::string Menu::game_language_code()const{
    return (game_lang>=0&&game_lang<kGameLangCount)?std::string(kGameLangs[game_lang].code):std::string{};
}
void Menu::start(){auto cfg=Flow::ReadSettings(Flow::kMenuCfg);source_usb=cfg["source"]=="usb";usb_scan_pending=source_usb;automatic_updates=cfg["check_updates"]!="0";startup_check_pending=automatic_updates;english=cfg["language"]=="en";beta_updates=cfg["update_channel"]=="beta";allow_exploit_donors=cfg["allow_exploit_donors"]=="1";library_filter=cfg["library_filter"]=="folder"?1:cfg["library_filter"]=="extracted"?2:0;game_lang=find_game_lang(cfg["game_language"]);if(cfg.count("games")&&Flow::IsFolder(cfg["games"]))folder=cfg["games"];scan();}
bool Menu::begin_usb_scan(){if(!usb_scan_pending||working||!in_library())return false;usb_scan_pending=false;return true;}
void Menu::set_usb_games(std::vector<Flow::Game> list){working=false;cancel=false;usb_games=std::move(list);screen=Screen::Library;scan();}
void Menu::folders(){dirs=Flow::ListFolders(picker);dirs.erase(std::remove_if(dirs.begin(),dirs.end(),[](const std::string& s){auto tail=s.size()>=4?s.substr(s.size()-4):"";std::transform(tail.begin(),tail.end(),tail.begin(),[](unsigned char c){return std::tolower(c);});return tail==".nup"||tail==".nsp"||tail==".nsz"||tail==".xci";}),dirs.end());folder_cursor=0;}
std::vector<std::string> Menu::message_lines(){
    std::vector<std::string> lines;std::istringstream input(detail);std::string paragraph;
    while(std::getline(input,paragraph)){auto wrapped=WrapLines(font,paragraph,19,720);if(wrapped.empty())lines.emplace_back();else lines.insert(lines.end(),wrapped.begin(),wrapped.end());}
    return lines;
}
void Menu::report(std::string t,std::string d,bool b,float f){title=std::move(t);detail=std::move(d);if(!working||!b)cancel=false;working=b;progress=f;message_scroll=0;screen=Screen::Message;}
void Menu::finish_job(std::string t,std::string d){report(std::move(t),std::move(d));}
Request Menu::request(Action action){
    if(action==Action::None)return {};
    if(!games[selected].usb_path.empty()){
        if(action==Action::LaunchSw1||action==Action::Launch||action==Action::ListDonors)
            return {action==Action::Launch?Action::LaunchSw1:action,{},games[selected].id,games[selected].title,{},{},games[selected].usb_path};
        report(tr("Jogo no USB","USB game"),tr("USB usa pastas extraídas. Mantenha o drive conectado. Use A para iniciar.","USB uses extracted folders. Keep the drive connected. Press A to launch."));return {};
    }
    const auto upd=games[selected].format!="nup"?effective_update(games[selected]):std::string{};
    if(action==Action::LaunchSw1||action==Action::ListDonors||action==Action::ExtractUsb){return {action,games[selected].path,games[selected].id,games[selected].title,{},upd};}
    try{auto cfg=game_settings(games[selected]);return {action,games[selected].path,games[selected].id,games[selected].title,{nx2link::parse_memory(cfg["memory"],true),nx2link::parse_memory(cfg["room"],false)},upd};}
    catch(const std::exception& e){report(tr("Perfil de memória inválido","Invalid memory profile"),std::string(e.what())+tr(". Abra Memória por jogo para restaurar o automático.",". Open Per-game memory to restore Automatic."));return {};}
}
void Menu::load_update_entries(){
    upd_entries.clear();
    upd_entries.push_back(std::string("[OFF] ")+tr("Desativar update (usar apenas jogo base)","Disable update (base game only)"));
    std::vector<std::string> files;
    auto subs=Flow::ListFolders(upd_picker,&files);
    for(const auto& d:subs){
        const auto ck=nx2link::detect_container_kind(d);
        if(ck==nx2link::ContainerKind::Nsp||ck==nx2link::ContainerKind::Nsz)upd_entries.push_back("[UPD] "+d);
        else if(ck==nx2link::ContainerKind::Unknown)upd_entries.push_back("[DIR] "+d);
    }
    for(const auto& f:files){
        const auto ck=nx2link::detect_container_kind(f);
        if(ck==nx2link::ContainerKind::Nsp||ck==nx2link::ContainerKind::Nsz)upd_entries.push_back("[UPD] "+f);
    }
    upd_cursor=0;
}
void Menu::open_update_picker(){
    upd_picker=Flow::IsFolder(folder)?folder:"/";
    load_update_entries();
    screen=Screen::UpdatePicker;
}
void Menu::open_memory(){
    if(games[selected].id.empty()){report(tr("Título não identificado","Unidentified title"),tr("Verifique o NUP antes de configurar o perfil.","Inspect the NUP before configuring its profile."));return;}
    try{auto cfg=game_settings(games[selected]);
        try{memory={nx2link::parse_memory(cfg["memory"],true),nx2link::parse_memory(cfg["room"],false)};}catch(...){memory={};}
        memory_cursor=0;screen=Screen::Memory;
    }catch(const std::exception& e){report(tr("Não foi possível abrir o perfil","Could not open profile"),e.what());}
}
void Menu::offer_update(const std::string& version,uint64_t size){working=false;update_version=version;update_size=size;screen=Screen::Update;}
void Menu::offer_restart(){working=false;screen=Screen::Restart;}
void Menu::load_game_mods(const Flow::Game& g){
    mod_entries.clear();
    if(g.id.empty())return;
    std::error_code ec;
    const auto mp=std::filesystem::u8path(Flow::OnCard(g.Folder()+"/mods"));
    if(!std::filesystem::is_directory(mp,ec)||ec)return;
    auto dir_has_file=[](const std::filesystem::path& p){
        std::error_code fec;
        if(!std::filesystem::is_directory(p,fec)||fec)return false;
        for(auto it=std::filesystem::recursive_directory_iterator(p,std::filesystem::directory_options::skip_permission_denied,fec);
            !fec&&it!=std::filesystem::recursive_directory_iterator();it.increment(fec)){
            if(it->is_regular_file(fec)&&!fec)return true;
        }
        return false;
    };
    std::vector<std::string> names;
    bool has_root=false;
    for(auto it=std::filesystem::directory_iterator(mp,ec);!ec&&it!=std::filesystem::directory_iterator();it.increment(ec)){
        std::error_code tec;
        const std::string nm=it->path().filename().u8string();
        if(nm.empty()||nm[0]=='.')continue;
        if(it->is_directory(tec)&&!tec){
            if(nm=="romfs"||nm=="exefs"){
                if(dir_has_file(it->path()))has_root=true;
            }else if(dir_has_file(it->path())){
                names.push_back(nm);
            }
        }else if(it->is_regular_file(tec)&&!tec){
            has_root=true;
        }
    }
    std::sort(names.begin(),names.end());
    if(has_root)names.push_back(".");
    if(names.empty())return;
    auto gcfg=game_settings(g);
    const auto it_en=gcfg.find("mods_enabled");
    if(it_en!=gcfg.end()){
        const std::string& v=it_en->second;
        for(const auto& nm:names){
            bool on=false;
            if(v!="NONE"){
                std::size_t pos=0;
                while(pos<=v.size()){
                    const std::size_t bar=v.find('|',pos);
                    const std::string tok=v.substr(pos,bar==std::string::npos?std::string::npos:bar-pos);
                    if(tok==nm){on=true;break;}
                    if(bar==std::string::npos)break;
                    pos=bar+1;
                }
            }
            mod_entries.push_back({nm,on});
        }
    }else{
        const bool def_on=(gcfg["mods"]!="0");
        for(const auto& nm:names)mod_entries.push_back({nm,def_on});
    }
}
void Menu::save_game_mods(const Flow::Game& g){
    if(g.id.empty())return;
    std::string val;
    for(const auto& m:mod_entries){
        if(!m.enabled)continue;
        if(!val.empty())val+='|';
        val+=m.name;
    }
    if(val.empty())val="NONE";
    auto cfg=game_settings(g);
    cfg["mods_enabled"]=val;
    cfg.erase("mods");
    Flow::WriteSettings(g.Folder()+"/game.cfg",cfg);
}
void Menu::show_mods_help(const Flow::Game& g){
    const std::string base_rel=g.Folder()+"/mods";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(Flow::OnCard(base_rel)),ec);
    std::string msg=tr("Pasta de mods pronta!\n\nJogo: ","Mods folder ready!\n\nGame: ");
    msg+=g.title+" ("+g.id+")\n";
    msg+=tr("Pasta: SD:","Folder: SD:")+base_rel+"/\n\n";
    msg+=english
        ?("How to add mods (works the same for Switch 1 & Switch 2):\n"
          "1. Copy each mod's own folder (with romfs/ and/or exefs/*.ips) directly into:\n"
          "   SD:"+base_rel+"/\n"
          "   Example: SD:"+base_rel+"/GerudoJoueuse/romfs/...\n"
          "2. Reopen Y -> Game options -> Mods to see every mod in a checklist.\n"
          "3. Press A to enable or disable each mod individually without deleting files.")
        :("Como adicionar mods (funciona igual no Switch 1 e Switch 2):\n"
          "1. Copie a pasta mãe de cada mod (com romfs/ e/ou exefs/*.ips) diretamente para dentro de:\n"
          "   SD:"+base_rel+"/\n"
          "   Exemplo: SD:"+base_rel+"/GerudoJoueuse/romfs/...\n"
          "2. Volte em Y -> Opções do jogo -> Mods para ver todos os mods em lista.\n"
          "3. Aperte A para ativar ou desativar cada mod individualmente sem apagar os arquivos.");
    report(tr("Mods do jogo","Game mods"),msg);
}
void Menu::open_donors(std::vector<DonorEntry> list){
    working=false;donors=std::move(list);donor_cursor=0;selected_donor=0;donor_reqs.clear();
    if(!games.empty()&&!games[selected].id.empty()){
        auto cfg=game_settings(games[selected]);
        if(cfg["donor_mode"]=="chosen"&&!cfg["donor_id"].empty()){
            selected_donor=std::strtoull(cfg["donor_id"].c_str(),nullptr,16);
            for(size_t i=0;i<donors.size();++i)if(donors[i].id==selected_donor){donor_cursor=int(i)+1;break;}
        }
        nx2link::Sw1ExtractInfo ex;
        if(nx2link::read_extracted_sw1_info(std::filesystem::u8path(Flow::OnCard(games[selected].Folder()+"/game")),ex)){
            donor_reqs=nx2link::format_sw1_donor_reqs(ex,english);
        }else{
            donor_reqs=tr("Extraia o jogo uma vez para ver os requisitos de doador (SysRes / serviços).",
                          "Extract the game once to inspect donor requirements (SysRes / services).");
        }
    }
    screen=Screen::Donor;
}
bool Menu::begin_startup_check(Action requested,bool operation_active){
    if(!automatic_updates||requested==Action::CheckUpdate)startup_check_pending=false;
    if(!startup_check_pending||operation_active||!in_library()||requested!=Action::None)return false;
    startup_check_pending=false;return true;
}
void Menu::finish_auto_check(bool failed,bool canceled){working=false;cancel=false;screen=Screen::Library;update_notice=failed&&!canceled?tr("Não foi possível verificar atualizações. R permite tentar novamente.","Could not check for updates. Press R to try again."):"";}
Request Menu::update(Keys k){
    if(working){if(k.b)cancel=true;return {};}
    if(screen==Screen::Settings){
        if(k.b){screen=Screen::Library;return {};}
        if(k.up)settings_cursor=(settings_cursor+6)%7;
        if(k.down)settings_cursor=(settings_cursor+1)%7;
        if(k.a||k.left||k.right){
            auto cfg=Flow::ReadSettings(Flow::kMenuCfg);
            if(settings_cursor==0){
                cfg["check_updates"]=automatic_updates?"0":"1";
                if(Flow::WriteSettings(Flow::kMenuCfg,cfg))automatic_updates=!automatic_updates;
                else report(tr("Não foi possível salvar","Could not save"),tr("A preferência anterior foi mantida.","The previous preference was kept."));
            }else if(settings_cursor==1){
                cfg["language"]=english?"pt":"en";
                if(Flow::WriteSettings(Flow::kMenuCfg,cfg))english=!english;
                else report(tr("Não foi possível salvar","Could not save"),tr("A preferência anterior foi mantida.","The previous preference was kept."));
            }else if(settings_cursor==2){
                cfg["update_channel"]=beta_updates?"stable":"beta";
                if(Flow::WriteSettings(Flow::kMenuCfg,cfg))beta_updates=!beta_updates;
                else report(tr("Não foi possível salvar","Could not save"),tr("A preferência anterior foi mantida.","The previous preference was kept."));
            }else if(settings_cursor==3){
                const int next=(library_filter+(k.left?2:1))%3;
                cfg["library_filter"]=next==1?"folder":next==2?"extracted":"all";
                if(Flow::WriteSettings(Flow::kMenuCfg,cfg)){library_filter=next;scan();}
                else report(tr("Não foi possível salvar","Could not save"),tr("A preferência anterior foi mantida.","The previous preference was kept."));
            }else if(settings_cursor==4){
                const int next=(game_lang+(k.left?kGameLangCount-1:1))%kGameLangCount;
                cfg["game_language"]=kGameLangs[next].code;
                if(Flow::WriteSettings(Flow::kMenuCfg,cfg))game_lang=next;
                else report(tr("Não foi possível salvar","Could not save"),tr("A preferência anterior foi mantida.","The previous preference was kept."));
            }else if(settings_cursor==6){
                const bool next=!source_usb;cfg["source"]=next?"usb":"sd";
                if(Flow::WriteSettings(Flow::kMenuCfg,cfg)){source_usb=next;usb_scan_pending=next;selected=0;scan();screen=Screen::Library;}
            }else{
                const bool next=!allow_exploit_donors;
                cfg["allow_exploit_donors"]=next?"1":"0";
                if(Flow::WriteSettings(Flow::kMenuCfg,cfg)){
                    allow_exploit_donors=next;
                    if(next){
                        report(tr("Atenção — risco ao desbloqueio","Warning — exploit risk"),
                               tr("Jogos de exploit (Civilization VII, SmileBASIC 4 e Seedsow Lullaby) agora aparecem na escolha MANUAL de doador (Y → Doador) com a marca [EXPLOIT!].\n\nEles NUNCA são escolhidos no modo automático.\n\nUse APENAS um título que você NÃO usa para ativar o desbloqueio — usar o jogo do seu exploit como doador pode afetar ou sobrescrever o save do desbloqueio!",
                                  "Exploit titles (Civilization VII, SmileBASIC 4, and Seedsow Lullaby) now appear in MANUAL donor selection (Y → Donor) marked [EXPLOIT!].\n\nThey are NEVER chosen in automatic mode.\n\nOnly pick a title you do NOT use to trigger your exploit — using your active exploit title as a donor may affect or overwrite its exploit save!"));
                    }
                }else report(tr("Não foi possível salvar","Could not save"),tr("A preferência anterior foi mantida.","The previous preference was kept."));
            }
        }
        return {};
    }
    if(screen==Screen::ExtractDestination){
        if(k.b){screen=Screen::Options;return {};}
        if(k.up||k.down||k.left||k.right)extraction_cursor=1-extraction_cursor;
        if(k.a){
            if(extraction_cursor==0){screen=Screen::Library;return request(Action::Prepare);}
            screen=Screen::ConfirmUsb;
        }
        return {};
    }
    if(screen==Screen::ConfirmUsb){
        if(k.b){screen=Screen::ExtractDestination;return {};}
        if(k.a){screen=Screen::Library;return request(Action::ExtractUsb);}
        return {};
    }
    if(screen==Screen::Message){
        if(k.a||k.b)screen=Screen::Library;
        if(k.up&&message_scroll>0)--message_scroll;
        auto count=message_lines().size();if(k.down&&message_scroll+9<count)++message_scroll;
        return {};
    }
    if(screen==Screen::Update){if(k.b)screen=Screen::Library;if(k.a)return {Action::InstallUpdate,{},{}};return {};}
    if(screen==Screen::Restart){if(k.a)return {Action::Restart,{},{}};if(k.b||k.plus)return {Action::Exit,{},{}};return {};}
    if(screen==Screen::UpdatePicker){
        if(k.up&&upd_cursor>0)--upd_cursor;
        if(k.down&&upd_cursor+1<int(upd_entries.size()))++upd_cursor;
        if(k.x){
            try{
                auto cfg=game_settings(games[selected]);cfg["update_path"]="";
                Flow::WriteSettings(games[selected].Folder()+"/game.cfg",cfg);
                report(tr("Update restaurado","Update reset"),tr("Seleção manual removida (voltou para detecção automática).","Manual selection cleared (back to automatic detection)."));
            }catch(const std::exception& e){report(tr("Não foi possível salvar","Could not save"),e.what());}
            return {};
        }
        if(k.b){if(upd_picker=="/"||upd_picker==folder)screen=Screen::Options;else{upd_picker=parent(upd_picker);load_update_entries();}return {};}
        if(k.a&&!upd_entries.empty()){
            const std::string& item=upd_entries[upd_cursor];
            if(item.rfind("[OFF] ",0)==0){
                try{
                    auto cfg=game_settings(games[selected]);cfg["update_path"]="off";
                    if(!Flow::WriteSettings(games[selected].Folder()+"/game.cfg",cfg))throw std::runtime_error(tr("Não foi possível gravar game.cfg","Could not write game.cfg"));
                    report(tr("Update desativado","Update disabled"),tr("Este jogo será extraído sem update (apenas jogo base). Use X aqui para voltar ao automático.","This game will extract without updates (base game only). Press X here to restore automatic."));
                }catch(const std::exception& e){report(tr("Não foi possível salvar","Could not save"),e.what());}
                return {};
            }
            const bool is_dir=item.rfind("[DIR] ",0)==0;
            const std::string name=item.substr(6);
            const std::string full=(upd_picker=="/"?"":upd_picker)+"/"+name;
            if(is_dir){upd_picker=full;load_update_entries();}
            else{
                try{
                    auto cfg=game_settings(games[selected]);cfg["update_path"]=full;
                    if(!Flow::WriteSettings(games[selected].Folder()+"/game.cfg",cfg))throw std::runtime_error(tr("Não foi possível gravar game.cfg","Could not write game.cfg"));
                    report(tr("Update selecionado","Update selected"),name+tr("\nUse Y → Aplicar update / Re-extrair para instalar.","\nUse Y → Apply update / Re-extract to install."));
                }catch(const std::exception& e){report(tr("Não foi possível salvar","Could not save"),e.what());}
            }
        }
        return {};
    }
    if(screen==Screen::DeleteConfirm){
        if(k.b){screen=Screen::Options;return {};}
        const auto& g=games[selected];
        const bool has_orig=!g.path.empty(),has_prep=g.is_switch1&&sw1_extracted(g);
        std::vector<int> modes;
        if(has_orig&&has_prep)modes.push_back(0); // delete original only
        if(has_prep)modes.push_back(1);           // delete extracted game/ only
        if(has_orig)modes.push_back(2);           // delete original (+ extracted if any)
        if(modes.empty()){screen=Screen::Options;return {};}
        if(delete_cursor>=int(modes.size()))delete_cursor=int(modes.size())-1;
        if(k.up&&delete_cursor>0)--delete_cursor;
        if(k.down&&delete_cursor+1<int(modes.size()))++delete_cursor;
        if(k.a){
            try{
                const int mode=modes[delete_cursor];
                std::string derr;
                if(mode==0||mode==2){
                    if(!remove_tree_safe(std::filesystem::u8path(Flow::OnCard(g.path)),derr))throw std::runtime_error(derr);
                }
                if(mode==1||(mode==2&&has_prep)){
                    if(!remove_tree_safe(std::filesystem::u8path(Flow::OnCard(g.Folder()+"/game")),derr))throw std::runtime_error(derr);
                }
                scan();
                if(mode==0)report(tr("Arquivo original excluído","Original file deleted"),
                                  tr("Espaço liberado no cartão SD. A preparação extraída e os saves foram preservados.",
                                     "SD card space freed. The extracted game and saves were preserved."));
                else if(mode==1)report(tr("Preparação excluída","Preparation deleted"),
                                       has_orig?tr("Dados extraídos removidos. O arquivo original e os saves foram preservados.",
                                                   "Extracted data removed. The original file and saves were preserved.")
                                               :tr("Jogo removido da biblioteca. Os saves em lfs-save foram preservados.",
                                                   "Game removed from library. Saves in lfs-save were preserved."));
                else report(tr("Arquivos excluídos","Files deleted"),
                            tr("Jogo removido da biblioteca para liberar espaço no SD. Os saves foram preservados.",
                               "Game removed from library to free SD space. Saves were preserved."));
            }catch(const std::exception& e){report(tr("Não foi possível excluir","Could not delete"),e.what());}
        }
        return {};
    }
    if(screen==Screen::Donor){
        if(k.b){screen=Screen::Options;return {};}
        const int total=int(donors.size())+1; // 0 = Automatic, 1..N = installed Switch 1 titles
        if(k.up&&donor_cursor>0)--donor_cursor;
        if(k.down&&donor_cursor+1<total)++donor_cursor;
        if(k.a){
            try{
                auto cfg=game_settings(games[selected]);
                if(donor_cursor==0){cfg["donor_mode"]="auto";cfg["donor_id"]="";}
                else{
                    char hex[20];std::snprintf(hex,sizeof hex,"%016llx",static_cast<unsigned long long>(donors[donor_cursor-1].id));
                    cfg["donor_mode"]="chosen";cfg["donor_id"]=hex;
                }
                const auto path=games[selected].Folder()+"/game.cfg";
                if(!Flow::WriteSettings(path,cfg))throw std::runtime_error(tr("Não foi possível gravar game.cfg","Could not write game.cfg"));
                report(tr("Doador salvo","Donor saved"),donor_cursor==0?tr("Modo automático restaurado para este jogo.","Automatic donor restored for this game."):(std::string(tr("Doador definido: ","Donor set: "))+donors[donor_cursor-1].name));
            }catch(const std::exception& e){report(tr("Não foi possível salvar","Could not save"),e.what());}
        }
        return {};
    }
    if(screen==Screen::Memory){
        if(k.b){screen=Screen::Options;return {};}
        if(k.up||k.down)memory_cursor=1-memory_cursor;
        if(k.left||k.right){auto& v=memory_cursor==0?memory.game_mb:memory.loader_mb;v=nx2link::step_memory(v,k.right?1:-1,memory_cursor==0);}
        if(k.x)memory={};
        if(k.a){try{save_memory(games[selected],memory);report(tr("Perfil salvo","Profile saved"),tr("As reservas serão usadas ao abrir este jogo. O cache existente será mantido.","These reservations will be used when launching this game. Existing cache is preserved."));}catch(const std::exception& e){report(tr("Não foi possível salvar","Could not save"),std::string(e.what())+tr(". O perfil anterior foi preservado.",". The previous profile was preserved."));}}
        return {};
    }
    if(screen==Screen::Picker){
        if(k.up&&folder_cursor>0)--folder_cursor;
        if(k.down&&folder_cursor+1<int(dirs.size()))++folder_cursor;
        if(k.a&&!dirs.empty()){picker+=(picker=="/"?"":"/")+dirs[folder_cursor];folders();}
        if(k.b){if(picker=="/")screen=Screen::Library;else{picker=parent(picker);folders();}}
        if(k.y){folder=picker;save();scan();screen=Screen::Library;}
        return {};
    }
    if(screen==Screen::Mods){
        if(k.b){screen=Screen::Options;return {};}
        if(k.up&&mods_cursor>0)--mods_cursor;
        if(k.down&&mods_cursor+1<int(mod_entries.size()))++mods_cursor;
        if(k.a&&!mod_entries.empty()&&!games.empty()){
            mod_entries[mods_cursor].enabled=!mod_entries[mods_cursor].enabled;
            save_game_mods(games[selected]);
            return {};
        }
        if(k.x&&!games.empty()){show_mods_help(games[selected]);return {};}
        return {};
    }
    if(screen==Screen::Options){
        if(k.b){screen=Screen::Library;return {};}
        const int max_row=games[selected].usb_path.empty()?(games[selected].is_switch1?7:8):0;
        if(k.up&&cursor>0)--cursor;
        if(k.down&&cursor<max_row)++cursor;
        if(k.a){
            auto& g=games[selected];
            if(!g.usb_path.empty()&&cursor!=0){report(tr("Jogo no USB","USB game"),tr("O drive é somente leitura. Extração, exclusão e modo ficam na biblioteca SD.","The drive is read-only. Extraction, deletion and mode changes use the SD library."));return {};}
            auto handle_mods=[&]()->Request{
                if(g.id.empty()){
                    report(tr("Mods","Mods"),tr("Abra ou prepare este jogo uma vez para identificar o Title ID e criar a pasta de mods.","Open or prepare this game once to identify its Title ID and create the mods folder."));
                    return {};
                }
                load_game_mods(g);
                if(mod_entries.empty()){
                    show_mods_help(g);
                    return {};
                }
                mods_cursor=0;
                screen=Screen::Mods;
                return {};
            };
            if(cursor==1&&!g.path.empty()&&g.usb_path.empty()){
                extraction_cursor=0;screen=Screen::ExtractDestination;return {};
            }
            if(g.is_switch1){
                if(cursor==0){screen=Screen::Library;return request(Action::ListDonors);}
                if(cursor==1){screen=Screen::Library;return request(Action::Prepare);}
                if(cursor==2){
                    if(g.format!="nup"){open_update_picker();return {};}
                    if(g.id.size()>=2&&!(g.id[0]=='0'&&g.id[1]=='1')){
                        auto cfg=game_settings(g);
                        cfg.erase("force_lfs");
                        Flow::WriteSettings(g.Folder()+"/game.cfg",cfg);
                        g.is_switch1=false;
                        opt_debug_log=!g.id.empty()&&Flow::Exists(g.Folder()+"/debug");
                        cursor=0;
                    }
                    return {};
                }
                if(cursor==3){
                    if(!g.path.empty()||sw1_extracted(g)){delete_cursor=0;screen=Screen::DeleteConfirm;return {};}
                    return {};
                }
                if(cursor==4){screen=Screen::Library;return request(Action::Logs);}
                if(cursor==5&&!g.id.empty()){
                    auto cfg=game_settings(g);
                    if(opt_standin&&opt_sd_saves){opt_standin=true;opt_sd_saves=false;}
                    else if(opt_standin&&!opt_sd_saves){opt_standin=false;opt_sd_saves=false;}
                    else{opt_standin=true;opt_sd_saves=true;}
                    cfg["standin"]=opt_standin?"1":"0";
                    cfg["sd_saves"]=opt_sd_saves?"1":"0";
                    Flow::WriteSettings(g.Folder()+"/game.cfg",cfg);
                    return {};
                }
                if(cursor==6&&!g.id.empty()){
                    static constexpr unsigned kGpuSteps[]={0,32,64,96,128,192,256,384,512};
                    unsigned next=0;
                    for(std::size_t idx=0;idx<sizeof(kGpuSteps)/sizeof(kGpuSteps[0]);++idx){
                        if(kGpuSteps[idx]==opt_gpu_mb){next=kGpuSteps[(idx+1)%(sizeof(kGpuSteps)/sizeof(kGpuSteps[0]))];break;}
                    }
                    opt_gpu_mb=next;
                    auto cfg=game_settings(g);
                    if(opt_gpu_mb)cfg["gpu_mb"]=std::to_string(opt_gpu_mb);
                    else cfg.erase("gpu_mb");
                    Flow::WriteSettings(g.Folder()+"/game.cfg",cfg);
                    return {};
                }
                if(cursor==7)return handle_mods();
                screen=Screen::Library;return {};
            }
            if(cursor==0){open_memory();return {};}
            if(cursor==5){
                if(!g.path.empty()){delete_cursor=0;screen=Screen::DeleteConfirm;return {};}
                return {};
            }
            if(cursor==6)return handle_mods();
            if(cursor==7){
                if(!g.id.empty()&&g.format=="nup"){
                    auto cfg=game_settings(g);
                    cfg["force_lfs"]="1";
                    Flow::WriteSettings(g.Folder()+"/game.cfg",cfg);
                    g.is_switch1=true;
                    opt_standin=(cfg["standin"]!="0");
                    opt_sd_saves=opt_standin&&(cfg["sd_saves"]!="0");
                    const unsigned long gm=cfg["gpu_mb"].empty()?0ul:std::strtoul(cfg["gpu_mb"].c_str(),nullptr,10);
                    opt_gpu_mb=(gm>=32&&gm<=512)?static_cast<unsigned>(gm):0u;
                    cursor=0;
                    report(tr("Modo alterado para LayeredFS","Switched to LayeredFS mode"),
                           english
                           ?("When to use: for .nup titles (e.g. Switch 2 Editions) that crash in the direct loader because they use Switch 1 graphics (nvdrv).\n\n"
                             "What happens on launch:\n"
                             "- N Launcher extracts exefs/ and romfs.bin to SD:/switch/n-launcher/"+g.id+"/game/ (requires extra free SD space equal to the game's size).\n"
                             "- The game launches via LayeredFS over a Switch 1 donor title (configurable in Y -> Options -> Donor).\n"
                             "- You can switch back anytime in Y -> Options -> Mode, and reclaim SD space via Delete files / preparation.")
                           :("Quando usar: para jogos .nup (ex.: Switch 2 Editions) que fecham no loader direto por usarem gráficos de Switch 1 (nvdrv).\n\n"
                             "O que acontece ao iniciar:\n"
                             "- O N Launcher extrai exefs/ e romfs.bin para SD:/switch/n-launcher/"+g.id+"/game/ (usa espaço extra no cartão SD equivalente ao tamanho do jogo).\n"
                             "- O jogo abre via LayeredFS sobre um doador de Switch 1 (ajustável em Y -> Opções -> Doador).\n"
                             "- Você pode voltar para o Loader direto quando quiser em Y -> Opções -> Modo, e liberar espaço em Excluir arquivos / preparação."));
                }
                return {};
            }
            if(cursor==8){
                if(g.id.empty()){
                    report(tr("Log detalhado (debug)","Detailed debug log"),tr("Abra ou prepare este jogo uma vez para identificar o Title ID primeiro.","Open or prepare this game once to identify its Title ID first."));
                    return {};
                }
                const auto dp=std::filesystem::u8path(Flow::OnCard(g.Folder()+"/debug"));
                std::error_code dec;
                if(opt_debug_log){
                    std::filesystem::remove(dp,dec);
                    opt_debug_log=std::filesystem::exists(dp,dec);
                }else{
                    std::filesystem::create_directories(dp.parent_path(),dec);
                    {std::ofstream out(dp,std::ios::binary);}
                    opt_debug_log=std::filesystem::exists(dp,dec);
                }
                return {};
            }
            screen=Screen::Library;return request(cursor==1?Action::Prepare:cursor==2?Action::Inspect:cursor==3?Action::Probe:cursor==4?Action::Logs:Action::None);
        }
        return {};
    }
    if(k.plus)return {Action::Exit,{}};
    if(k.r){update_notice.clear();return {Action::CheckUpdate,{},{}};}
    if(k.l){settings_cursor=0;screen=Screen::Settings;return {};}
    if(k.zr){
        library_filter=(library_filter+1)%3;
        auto cfg=Flow::ReadSettings(Flow::kMenuCfg);
        cfg["library_filter"]=library_filter==1?"folder":library_filter==2?"extracted":"all";
        Flow::WriteSettings(Flow::kMenuCfg,cfg);
        scan();return {};
    }
    if(k.minus&&source_usb){report(tr("Biblioteca USB","USB library"),tr("Pastas com exefs/, info.txt e romfs.bin. X relê. L → Origem dos jogos volta ao SD.","Folders with exefs/, info.txt and romfs.bin. X rescans. L → Games from returns to SD."));return {};}
    if(k.minus){picker=Flow::IsFolder(folder)?folder:"/";folders();screen=Screen::Picker;return {};}
    if(k.x){if(source_usb)return {Action::ScanUsb,{},{}};scan();return {};}
    if(games.empty())return {};
    if(k.right&&selected+1<int(games.size()))++selected;
    if(k.left&&selected>0)--selected;
    if(k.down)selected=std::min(selected+3,int(games.size())-1);
    if(k.up)selected=std::max(0,selected-3);
    if(k.y){
        screen=Screen::Options;cursor=0;
        const auto& g=games[selected];
        load_game_mods(g);
        if(!g.id.empty()&&g.is_switch1){
            auto gcfg=game_settings(g);
            opt_standin=(gcfg["standin"]!="0");
            opt_sd_saves=opt_standin&&(gcfg["sd_saves"]!="0");
            const unsigned long gm=gcfg["gpu_mb"].empty()?0ul:std::strtoul(gcfg["gpu_mb"].c_str(),nullptr,10);
            opt_gpu_mb=(gm>=32&&gm<=512)?static_cast<unsigned>(gm):0u;
        }else{opt_standin=true;opt_sd_saves=true;opt_gpu_mb=0;}
        opt_debug_log=!g.id.empty()&&Flow::Exists(g.Folder()+"/debug");
    }
    if(k.a){
        const auto& g=games[selected];
        if(!g.error.empty()){report(tr("Não foi possível abrir","Could not open"),g.error);return {};}
        if(!g.id.empty()){
            auto gcfg=game_settings(g);
            if(gcfg.find("mods_enabled")==gcfg.end()){
                load_game_mods(g);
                if(!mod_entries.empty())save_game_mods(g);
            }
        }
        if(g.is_switch1)return request(Action::LaunchSw1);
        return request(Action::Launch);
    }
    return {};
}
void Menu::draw(Canvas& c){
    ++frames;
    c.Clear(bg);
    c.FillRect(0,0,86,720,MakeColor(16,23,32));
    c.FillRoundRect(19,27,48,48,14,accent);text(c,32,61,"N",32,bg);
    c.FillRoundRect(20,132,47,47,12,MakeColor(36,72,69));
    for(int dx:{0,12})for(int dy:{0,12})c.FillRoundRect(32+dx,144+dy,9,9,2,accent);
    text(c,28,687,source_usb?"USB":"SD",16,muted);
    text(c,116,53,"N Launcher",29);text(c,116,80,tr("Sua biblioteca, direto no console.","Your library, right on the console."),16,muted);
    c.FillRoundRect(1040,31,202,34,17,panel);text(c,1058,54,"SWITCH 2  /  " NX2LINK_VERSION,14,accent);
    c.FillRect(115,101,1128,1,line);
    const char* filter_label=library_filter==1?tr("Pasta atual","Current folder"):library_filter==2?tr("Extraídos","Extracted"):tr("Todos","All");
    text(c,116,139,tr("BIBLIOTECA","LIBRARY"),13,accent);
    text(c,620,139,std::string(tr("ZR  Filtro: ","ZR  Filter: "))+filter_label,14,library_filter?accent:muted);
    text(c,875,139,tr("L  Ajustes","L  Settings"),14,muted);
    text(c,1050,139,std::to_string(games.size())+tr(" jogos encontrados"," games found"),14,muted);
    if(games.empty()){
        text(c,155,260,source_usb?tr("Biblioteca USB vazia","USB library empty"):tr("Sua biblioteca começa aqui","Your library starts here"),36);
        text(c,155,305,source_usb?tr("Use pastas com exefs/, info.txt e romfs.bin.","Use folders with exefs/, info.txt and romfs.bin."):tr("Escolha a pasta onde estão seus jogos NUP.","Choose the folder containing your NUP games."),22,muted);
        text(c,155,344,source_usb?tr("X relê o USB. L → Origem dos jogos volta ao SD.","X rescans USB. L → Games from returns to SD."):tr("Arquivos completos e pastas com partes 00, 01… são aceitos.","Single files and split folders (00, 01…) are supported."),18,muted);
        c.FillRoundRect(155,387,260,52,12,accent);text(c,174,421,source_usb?tr("X  Reler USB","X  Rescan USB"):tr("−  Escolher pasta","−  Choose folder"),22,bg);
    }else{
        const int page=selected/6*6;
        for(int i=page;i<std::min(page+6,int(games.size()));++i){
            auto& g=games[i];const int x=116+(i-page)%3*380,y=162+(i-page)/3*220;
            const bool focus=i==selected;
            c.FillRoundRect(x-3,y-3,365,206,17,focus?accent:line);
            c.FillRoundRect(x,y,359,200,14,panel);
            const std::string ikey=!g.id.empty()?g.id:g.path;
            auto [it,added]=icons.try_emplace(ikey);
            if(added&&!g.id.empty())Images::LoadFile(Flow::OnCard(std::string(Flow::kCache)+"/"+g.id+".jpg"),it->second,256);
            c.FillRoundRect(x+14,y+14,130,130,12,MakeColor(35,48,63));
            if(!it->second.Empty())image(c,it->second,x+18,y+18,122,122);
            else{text(c,x+58,y+95,"N",49,accent);}
            const char* card_status=!g.error.empty()?tr("VERIFICAR ARQUIVO","CHECK FILE"):(g.is_switch1&&sw1_extracted(g)?tr("EXTRAÍDO · PRONTO","EXTRACTED · READY"):tr("PRONTO PARA VERIFICAR","READY TO VERIFY"));
            text(c,x+158,y+40,card_status,10,g.error.empty()?accent:MakeColor(255,171,123));
            auto lines=WrapLines(font,g.title,21,184);int ty=y+73;
            for(std::size_t j=0;j<std::min<std::size_t>(3,lines.size());++j){text(c,x+158,ty,fit(lines[j],184,21),21);ty+=25;}
            text(c,x+158,y+153,Flow::HumanSize(g.size),17,muted);
            const auto sw1_color=MakeColor(96,198,255);
            const auto plat_color=g.is_switch1?sw1_color:accent;
            std::string badge=!g.usb_path.empty()?"USB · LayeredFS":g.format=="nup"?(g.is_switch1?"SW1 · NUP":"SW2 · NUP"):(g.format=="xci"?"SW1 · XCI":g.format=="nsz"?"SW1 · NSZ":g.format=="sw1"?tr("SW1 · PRONTO","SW1 · READY"):"SW1 · NSP");
            if(g.parts>1)badge+=" · "+std::to_string(g.parts)+tr("P","P");
            if(!g.update_path.empty())badge+=" · +UPD";
            text(c,x+16,y+180,badge,12,plat_color);
            text(c,x+202,y+180,g.id.empty()?tr("ID indisponível","ID unavailable"):g.id,11,muted);
        }
    }
    if(!update_notice.empty())text(c,116,607,fit(update_notice,1125,16),16,muted);
    c.FillRoundRect(116,620,1125,37,9,panel);text(c,132,644,fit(source_usb?tr("USB · X reler · mantenha o drive conectado durante o jogo","USB · X rescan · keep the drive connected while playing"):folder,1080,15),15,muted);
    text(c,117,692,tr("A  Jogar","A  Play"),19,accent);text(c,258,692,tr("Y  Opções","Y  Options"),18);text(c,430,692,tr("X  Recarregar","X  Refresh"),18,muted);
    text(c,641,692,tr("−  Pasta","−  Folder"),18,muted);text(c,813,692,tr("R  Atualizações","R  Updates"),18,muted);text(c,1123,692,tr("+  Sair","+  Exit"),18,muted);
    if(screen!=Screen::Library){
        c.FillRect(0,0,1280,720,MakeColor(0,0,0,185));
        c.FillRoundRect(238,126,805,476,22,panel);
        if(screen==Screen::Settings){
            text(c,270,170,tr("Ajustes do aplicativo","App settings"),26);
            const char* s_labels[]={
                tr("Verificar atualizações ao abrir","Check for updates on startup"),
                tr("Idioma do menu / Language","Menu language / Idioma"),
                tr("Canal de atualização","Update channel"),
                tr("Filtro da biblioteca","Library filter"),
                tr("Idioma dos jogos (Switch 2)","Game language (Switch 2)"),
                tr("Doador manual de exploit (SW1)","Manual exploit donor (SW1)"),
                tr("Origem dos jogos","Games from")
            };
            const char* gl_val=english?kGameLangs[game_lang].en:kGameLangs[game_lang].pt;
            const char* s_values[]={
                automatic_updates?tr("Ativada","Enabled"):tr("Desativada","Disabled"),
                english?"English":"Português",
                beta_updates?tr("Testes (Beta)","Test (Beta)"):tr("Estável","Stable"),
                filter_label,
                gl_val,
                allow_exploit_donors?tr("Permitido (risco!)","Allowed (risk!)"):tr("Bloqueado","Blocked"),
                source_usb?"USB":"SD"
            };
            for(int i=0;i<7;++i){
                int y=192+i*38;
                c.FillRoundRect(265,y,750,32,9,settings_cursor==i?MakeColor(36,72,69):bg);
                text(c,283,y+23,s_labels[i],18,settings_cursor==i?accent:white);
                text(c,785,y+23,fit(s_values[i],215,16),16,accent);
            }
            const char* s_help=settings_cursor==6
                ?tr("Experimental. Pastas em FAT32/exFAT via fork USB do kaiHEN (hen + ro). Mantenha o drive conectado; X relê. NUP/NSP/XCI usam SD.","Experimental. FAT32/exFAT folders via the kaiHEN USB fork (hen + ro). Keep the drive connected; X rescans. NUP/NSP/XCI use SD.")
                :settings_cursor==0
                ?tr("Ao abrir o N Launcher, consulta se existe uma nova versão. Você confirma antes de baixar e instalar. A opção R continua disponível.",
                    "Checks for a new release when N Launcher starts. You confirm before anything is downloaded or installed. R remains available anytime.")
                :settings_cursor==1
                ?tr("Altera o idioma da interface do N Launcher entre Português e English. A preferência é salva automaticamente.",
                    "Switches the N Launcher interface language between Português and English. Your choice is saved automatically.")
                :settings_cursor==2
                ?tr("Estável instala apenas releases públicas. Testes (Beta) permite baixar builds de teste (beta-latest) direto pelo R sem afetar usuários estáveis.",
                    "Stable installs public releases only. Test (Beta) lets you install rolling test builds (beta-latest) via R without affecting stable users.")
                :settings_cursor==3
                ?tr("Escolhe o que exibir na biblioteca: Todos, apenas os arquivos da Pasta atual, ou apenas jogos Switch 1 Extraídos (atalho: ZR na biblioteca).",
                    "Choose what to show in the library: All, only files in the Current folder, or only Extracted Switch 1 games (shortcut: ZR in library).")
                :settings_cursor==4
                ?tr("Força o idioma informado aos jogos Switch 2 (.nup) mesmo com o console em inglês (ex.: CivSwitch). Sistema mantém o idioma padrão do console.",
                    "Overrides the language reported to Switch 2 (.nup) games even when the console is in English (e.g., CivSwitch). System keeps the console default.")
                :tr("Permite listar jogos de exploit (Civ VII, SmileBASIC 4, Seedsow) na escolha MANUAL de doador. Nunca são usados no automático. Risco de afetar o desbloqueio!",
                    "Allows exploit titles (Civ VII, SmileBASIC 4, Seedsow) in MANUAL donor selection. Never used automatically. Risk of affecting your exploit save!");
            int y=476;for(const auto& row:WrapLines(font,s_help,16,720)){text(c,273,y,row,16,muted);y+=23;}
            text(c,273,578,tr("A / Esq / Dir  Alterar   ·   B  Voltar","A / Left / Right  Change   ·   B  Back"),18,accent);
        }else if(screen==Screen::ExtractDestination){
            text(c,270,175,tr("Destino da extração","Extraction destination"),28);
            text(c,270,215,fit(games[selected].title,730,19),19,muted);
            const char* choices[]={games[selected].is_switch1?tr("SD — Extrair sem iniciar","SD — Extract without launching"):tr("SD — Preparar para o loader direto","SD — Prepare for the direct loader"),tr("USB — Extrair jogo completo","USB — Extract the complete game")};
            for(int i=0;i<2;++i){const int y=265+i*60;c.FillRoundRect(265,y,750,48,9,extraction_cursor==i?panel:bg);text(c,285,y+31,choices[i],21,extraction_cursor==i?accent:white);}
            text(c,273,445,tr("USB: FAT32 ou exFAT. O arquivo original fica no SD.","USB: FAT32 or exFAT. The source stays on SD."),18,muted);
            text(c,273,480,tr("Um jogo já existente no destino não será substituído.","An existing destination game will not be replaced."),18,muted);
            text(c,273,568,tr("A  Escolher   ·   B  Voltar","A  Select   ·   B  Back"),18,accent);
        }else if(screen==Screen::ConfirmUsb){
            text(c,270,175,tr("Gravar este jogo no USB?","Write this game to USB?"),28);
            text(c,270,220,fit(games[selected].title,730,19),19,white);
            const char* help=tr("O app vai criar uma nova pasta e gravar o jogo diretamente no USB. Não remova o drive durante a operação. FAT32 usa partes 00, 01…; exFAT mantém um arquivo. B cancela a extração. Uma saída incompleta não aparece na biblioteca. O arquivo original e os saves são preservados.","The app will create a new folder and write the game directly to USB. Keep the drive connected. FAT32 uses parts 00, 01…; exFAT keeps one file. B cancels extraction. Incomplete output stays hidden from the library. Source files and saves are preserved.");
            int y=275;for(const auto& row:WrapLines(font,help,18,720)){text(c,273,y,row,18,muted);y+=27;}
            text(c,273,568,tr("A  Confirmar gravação   ·   B  Voltar","A  Confirm writing   ·   B  Back"),18,accent);
        }else if(screen==Screen::Picker){
            text(c,270,171,tr("Onde estão seus jogos?","Where are your games?"),28);text(c,270,207,fit(picker,730,16),16,accent);
            if(dirs.empty())text(c,273,274,tr("Nenhuma subpasta. Y seleciona esta pasta.","No subfolders. Press Y to use this folder."),19,muted);
            int first=folder_cursor/6*6;
            for(int i=first;i<std::min(first+6,int(dirs.size()));++i){int y=229+(i-first)*47;c.FillRoundRect(265,y,750,42,8,i==folder_cursor?MakeColor(36,72,69):panel);text(c,282,y+28,fit(dirs[i],705,19),19,i==folder_cursor?accent:white);}
            text(c,274,574,tr("A  Abrir   ·   B  Voltar   ·   Y  Usar esta pasta","A  Open   ·   B  Back   ·   Y  Use this folder"),18,accent);
        }else if(screen==Screen::Options){
            const auto& g=games[selected];
            std::string sub=g.title;
            if(!g.id.empty())sub+=" · "+g.id;
            if(g.is_switch1&&sw1_extracted(g)){
                nx2link::Sw1ExtractInfo ex;
                if(nx2link::read_extracted_sw1_info(std::filesystem::u8path(Flow::OnCard(g.Folder()+"/game")),ex)&&!ex.version.empty()){
                    sub+=" · "+std::string(tr("Extraído v","Extracted v"))+ex.version;
                }
            }
            text(c,270,175,tr("Opções do jogo","Game options"),28);text(c,270,210,fit(sub,730,18),18,muted);
            std::string row_str[9];
            const int nrows=g.usb_path.empty()?(g.is_switch1?8:9):1;
            int active_mods=0;
            for(const auto& m:mod_entries)if(m.enabled)++active_mods;
            const std::string mods_row=!mod_entries.empty()
                ?(active_mods>0
                    ?(std::string("Mods: ")+std::to_string(active_mods)+" / "+std::to_string(mod_entries.size())+tr(" ativos…"," active…"))
                    :(std::string(tr("Mods: Nenhum ativo (","Mods: None active ("))+std::to_string(mod_entries.size())+tr(" disp.)…"," avail.)…")))
                :tr("Mods: Configurar pasta / ver instruções…","Mods: Set up folder / view instructions…");
            if(g.is_switch1){
                const std::string upd=g.format!="nup"?effective_update(g):std::string{};
                row_str[0]=tr("Doador (LayeredFS)","Donor title (LayeredFS)");
                row_str[1]=!upd.empty()
                    ?(std::string(tr("Aplicar update","Apply update"))+(g.update_version.empty()?"":(" v"+g.update_version))+tr(" / Re-extrair"," / Re-extract"))
                    :tr("Extrair jogo → SD / USB…","Extract game → SD / USB…");
                row_str[2]=g.format=="nup"
                    ?((g.id.size()>=2&&!(g.id[0]=='0'&&g.id[1]=='1'))
                        ?tr("Modo: LayeredFS (voltar p/ Loader direto)","Mode: LayeredFS (switch to Direct loader)")
                        :tr("Update: Embutido no NUP","Update: Bundled in NUP"))
                    :!upd.empty()
                    ?(std::string(tr("Update: ","Update: "))+basename_of(upd))
                    :(update_is_disabled(g)?tr("Update: Desativado (alterar)","Update: Disabled (change)"):tr("Selecionar update manualmente (.nsp/.nsz)","Select update manually (.nsp/.nsz)"));
                row_str[3]=tr("Excluir arquivos / preparação…","Delete files / preparation…");
                row_str[4]=tr("Ver registros da última operação","View last operation logs");
                row_str[5]=!opt_standin
                    ?tr("Stand-in + Saves no SD: Desativado","Stand-in + SD saves: Off")
                    :opt_sd_saves
                    ?tr("Stand-in + Saves no SD: Ativado","Stand-in + SD saves: On")
                    :tr("Stand-in: Ativado · Saves: Troca doador","Stand-in: On · Saves: Swap donor");
                row_str[6]=opt_gpu_mb
                    ?(std::string(tr("Memória GPU (LayeredFS): ","GPU memory (LayeredFS): "))+std::to_string(opt_gpu_mb)+tr(" MB (Avançado)"," MB (Advanced)"))
                    :tr("Memória GPU (LayeredFS): Automático","GPU memory (LayeredFS): Automatic");
                row_str[7]=mods_row;
            }else{
                row_str[0]=tr("Memória por jogo","Per-game memory");
                row_str[1]=tr("Preparar no SD / Extrair para USB…","Prepare on SD / Extract to USB…");
                row_str[2]=tr("Conferir integridade do índice","Inspect index integrity");
                row_str[3]=tr("Testar carregador da sessão","Test session loader");
                row_str[4]=tr("Ver registros da última operação","View last operation logs");
                row_str[5]=tr("Excluir arquivo (.nup)…","Delete file (.nup)…");
                row_str[6]=mods_row;
                row_str[7]=tr("Modo: Loader direto (trocar p/ LayeredFS)","Mode: Direct loader (switch to LayeredFS)");
                row_str[8]=opt_debug_log
                    ?tr("Log detalhado (debug): Ligado","Detailed debug log: On")
                    :tr("Log detalhado (debug): Desligado","Detailed debug log: Off");
            }
            const int rstep=nrows>8?35:39;
            const int rh=nrows>8?31:34;
            const int rty=nrows>8?21:23;
            const int rtop=nrows>8?222:226;
            const int rfs=nrows>8?16:17;
            for(int i=0;i<nrows;++i){int y=rtop+i*rstep;c.FillRoundRect(265,y,750,rh,9,cursor==i?MakeColor(36,72,69):bg);text(c,284,y+rty,fit(row_str[i],710,rfs),rfs,cursor==i?accent:white);}
            text(c,272,564,tr("A  Selecionar   ·   B  Voltar","A  Select   ·   B  Back"),18,muted);
        }else if(screen==Screen::Mods){
            const auto& g=games[selected];
            std::string sub=g.title+(g.id.empty()?"":(" · "+g.id));
            text(c,270,175,tr("Mods do jogo","Game mods"),28);text(c,270,210,fit(sub,730,17),17,muted);
            int first=mods_cursor/6*6;
            for(int i=first;i<std::min(first+6,int(mod_entries.size()));++i){
                int y=232+(i-first)*47;
                const auto& m=mod_entries[i];
                const std::string label=(m.enabled?"[X] ":"[ ] ")+(m.name=="."?std::string(tr("Mods (pasta raiz)","Mods (root folder)")):m.name);
                c.FillRoundRect(265,y,750,41,8,i==mods_cursor?MakeColor(36,72,69):bg);
                text(c,284,y+27,fit(label,710,18),18,i==mods_cursor?accent:(m.enabled?white:muted));
            }
            text(c,272,564,tr("A  Ativar/Desativar   ·   X  Instruções   ·   B  Voltar","A  Toggle   ·   X  Instructions   ·   B  Back"),17,muted);
        }else if(screen==Screen::UpdatePicker){
            text(c,270,171,tr("Selecionar update (.nsp / .nsz)","Select update (.nsp / .nsz)"),26);
            text(c,270,204,fit(upd_picker,730,15),15,accent);
            if(upd_entries.empty())text(c,273,274,tr("Nenhum .nsp/.nsz ou subpasta aqui.","No .nsp/.nsz or subfolders here."),19,muted);
            int first=upd_cursor/6*6;
            for(int i=first;i<std::min(first+6,int(upd_entries.size()));++i){
                int y=229+(i-first)*47;
                c.FillRoundRect(265,y,750,42,8,i==upd_cursor?MakeColor(36,72,69):bg);
                text(c,282,y+28,fit(upd_entries[i],705,18),18,i==upd_cursor?accent:white);
            }
            text(c,273,574,tr("A  Selecionar/Abrir  ·  X  Automático  ·  B  Voltar","A  Select/Open  ·  X  Automatic  ·  B  Back"),17,accent);
        }else if(screen==Screen::DeleteConfirm){
            const auto& g=games[selected];
            const bool is_nup=g.format=="nup"&&!g.is_switch1;
            const bool has_orig=!g.path.empty(),has_prep=g.is_switch1&&sw1_extracted(g);
            std::vector<std::pair<std::string,std::string>> opts;
            if(has_orig&&has_prep)opts.push_back({tr("Excluir arquivo original (.nsp/.xci/.nsz)","Delete original file (.nsp/.xci/.nsz)"),
                                                  tr("Mantém a preparação extraída pronta para jogar.","Keeps the extracted game ready to play.")});
            if(has_prep)opts.push_back({tr("Excluir preparação (dados extraídos)","Delete preparation (extracted data)"),
                                        has_orig?tr("Libera espaço e mantém o arquivo original.","Frees space and keeps the original file.")
                                                :tr("Remove o jogo da biblioteca.","Removes the game from the library.")});
            if(has_orig)opts.push_back({has_prep?tr("Excluir original + preparação","Delete original + preparation")
                                                :(is_nup?tr("Excluir arquivo (.nup)","Delete file (.nup)")
                                                        :tr("Excluir arquivo original (.nsp/.xci/.nsz)","Delete original file (.nsp/.xci/.nsz)")),
                                        tr("Remove o jogo da biblioteca para liberar espaço.","Removes the game from the library to free space.")});
            text(c,270,175,tr("Excluir arquivos do jogo","Delete game files"),28);
            text(c,270,210,fit(g.title,730,18),18,accent);
            for(int i=0;i<int(opts.size());++i){
                int y=240+i*74;
                c.FillRoundRect(265,y,750,62,10,delete_cursor==i?MakeColor(88,40,40):bg);
                text(c,284,y+28,fit(opts[i].first,710,19),19,delete_cursor==i?MakeColor(255,171,123):white);
                text(c,284,y+50,fit(opts[i].second,710,15),15,muted);
            }
            text(c,273,490,is_nup?tr("Os seus saves (save/) são sempre preservados.","Your saves (save/) are always preserved.")
                                 :tr("Os seus saves (lfs-save) são sempre preservados.","Your saves (lfs-save) are always preserved."),17,muted);
            text(c,273,574,tr("A  Confirmar exclusão   ·   B  Cancelar","A  Confirm delete   ·   B  Cancel"),18,MakeColor(255,171,123));
        }else if(screen==Screen::Donor){
            text(c,270,170,tr("Título doador (Switch 1)","Donor title (Switch 1)"),26);
            text(c,270,198,fit(games[selected].title,730,16),16,muted);
            if(!donor_reqs.empty())text(c,270,222,fit(donor_reqs,730,15),15,accent);
            const int total=int(donors.size())+1;
            const int first=donor_cursor/6*6;
            for(int i=first;i<std::min(first+6,total);++i){
                int y=242+(i-first)*46;
                std::string label=i==0?tr("Automático (recomendado)","Automatic (recommended)"):donors[i-1].name;
                c.FillRoundRect(265,y,750,40,8,i==donor_cursor?MakeColor(36,72,69):bg);
                text(c,284,y+27,fit(label,705,19),19,i==donor_cursor?accent:white);
            }
            text(c,273,574,tr("A  Selecionar doador   ·   B  Voltar","A  Select donor   ·   B  Back"),18,accent);
        }else if(screen==Screen::Memory){
            text(c,270,175,tr("Memória por jogo","Per-game memory"),28);text(c,270,210,fit(games[selected].title,730,18),18,muted);
            const char* labels[]={tr("Memória do jogo","Game memory"),tr("Reserva do carregador","Loader reservation")};
            for(int i=0;i<2;++i){int y=242+i*73;auto value=i==0?memory.game_mb:memory.loader_mb;std::string shown=value?std::to_string(value)+" MiB":tr("Automático","Automatic");
                c.FillRoundRect(265,y,750,61,10,memory_cursor==i?MakeColor(36,72,69):bg);text(c,284,y+39,labels[i],22,memory_cursor==i?accent:white);text(c,782,y+39,shown,20,accent);}
            std::string help=memory_cursor==0
                ?tr("Limite informado ao jogo na abertura. Valores altos demais podem impedir o início. Automático mantém o padrão.","Memory limit reported to the game at launch. Values too high may prevent startup. Automatic keeps the default.")
                :tr("Reserva inicial para módulos e leituras. Reservar demais reduz o espaço disponível ao jogo. Automático inicia com 1536 MiB e devolve o excedente.","Initial reservation for modules and reads. Reserving too much reduces space available to the game. Automatic starts with 1536 MiB and returns unused memory.");
            int y=433;for(const auto& line:WrapLines(font,help,18,720)){text(c,273,y,line,18,muted);y+=28;}
            text(c,273,574,tr("Esq/Dir  Ajustar  ·  A  Salvar  ·  X  Auto  ·  B  Cancelar","Left/Right  Adjust  ·  A  Save  ·  X  Auto  ·  B  Cancel"),16,accent);
        }else if(screen==Screen::Update){
            text(c,270,179,tr("Atualizar N Launcher","Update N Launcher"),28);text(c,273,238,std::string(tr("Versão atual: ","Current version: "))+NX2LINK_VERSION,22,muted);text(c,273,278,std::string(tr("Nova versão: ","New version: "))+update_version,24,accent);text(c,273,320,"Download: "+Flow::HumanSize(update_size),20,muted);
            text(c,273,398,tr("O aplicativo será verificado antes da instalação.","The application will be verified before installation."),19);text(c,273,432,tr("Jogos, cache, perfis e saves serão mantidos.","Games, cache, profiles and saves will be preserved."),19,muted);text(c,273,574,tr("A  Baixar e atualizar   ·   B  Cancelar","A  Download and update   ·   B  Cancel"),18,accent);
        }else if(screen==Screen::Restart){
            text(c,270,180,tr("Atualização instalada","Update installed"),28);text(c,273,252,tr("Reabra o N Launcher para usar a nova versão.","Reopen N Launcher to use the new version."),22);text(c,273,300,tr("A versão anterior fica preservada até a confirmação.","The previous version is kept until confirmed."),18,muted);text(c,273,574,tr("A  Reabrir agora   ·   B  Voltar ao hbmenu","A  Reopen now   ·   B  Return to hbmenu"),18,accent);
        }else{
            text(c,270,180,fit(title,730,28),28);
            auto lines=message_lines();int y=228;auto first=working&&lines.size()>9?lines.size()-9:message_scroll;
            for(std::size_t j=first;j<std::min(first+9,lines.size());++j){text(c,272,y,lines[j],19,muted);y+=29;}
            if(working){c.FillRoundRect(272,527,732,8,4,line);
                int x=progress<0?272+int((frames%90)/90.0f*530):272;
                int width=progress<0?202:int(732*std::clamp(progress,0.0f,1.0f));
                c.FillRoundRect(x,527,width,8,4,accent);text(c,272,574,cancel?tr("Cancelando na próxima etapa segura…","Canceling at the next safe step…"):tr("B  Cancelar ao concluir a etapa atual","B  Cancel after current step"),17,muted);}
            else text(c,272,574,lines.size()>9?tr("A / B  Voltar   ·   Direcional  Rolar texto","A / B  Back   ·   D-pad  Scroll text"):tr("A / B  Voltar à biblioteca","A / B  Back to library"),18,accent);
        }
    }
}
}
