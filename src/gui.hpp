// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "library.h"
#include "nx2link/profile.hpp"
#include "ui_views.h"
#include <map>

namespace nlauncher {
struct Keys {bool a{},b{},x{},y{},plus{},minus{},l{},r{},zr{},up{},down{},left{},right{};};
enum class Action {None, ScanUsb, ExtractUsb, Launch, LaunchSw1, ListDonors, Inspect, Prepare, Probe, Logs, CheckUpdate, InstallUpdate, Restart, Exit};
struct DonorEntry {std::uint64_t id{};std::string name;};
struct ModEntry {std::string name;bool enabled{};};
struct Request {Action action{};std::string path;std::string id;std::string title;nx2link::MemoryProfile memory{};std::string update_path{};std::string usb_path{};};
class Menu {
public:
    void start();
    void set_usb_games(std::vector<Flow::Game> list);
    bool usb_selected()const{return source_usb;}
    bool begin_usb_scan();
    Request update(Keys keys);
    void draw(SwitchFrontend::Ui::Canvas& canvas);
    void report(std::string title,std::string detail,bool busy=false,float fraction=-1);
    void offer_update(const std::string& version,uint64_t size);
    void offer_restart();
    void open_donors(std::vector<DonorEntry> list);
    void finish_auto_check(bool failed,bool canceled=false);
    bool startup_updates_enabled()const{return automatic_updates;}
    bool is_english()const{return english;}
    bool beta_channel()const{return beta_updates;}
    bool allow_exploit_manual()const{return allow_exploit_donors;}
    std::string game_language_code()const;
    const char* tr(const char* pt,const char* en)const{return english?en:pt;}
    bool begin_startup_check(Action requested,bool operation_active);
    bool in_library()const{return screen==Screen::Library;}
    void finish_job(std::string title,std::string detail);
    bool busy() const{return working;}
    bool wants_cancel() const{return cancel;}
private:
    Request request(Action);
    void open_memory();
    void open_update_picker();
    void load_update_entries();
    void load_game_mods(const Flow::Game& g);
    void save_game_mods(const Flow::Game& g);
    void show_mods_help(const Flow::Game& g);
    void scan();void folders();void save();
    void text(SwitchFrontend::Ui::Canvas&,int,int,std::string_view,int=20,SwitchFrontend::Ui::u32=0);
    std::string fit(std::string,int,int);
    std::vector<std::string> message_lines();
    std::vector<Flow::Game> games,usb_games;
    bool source_usb{},usb_scan_pending{};
    std::map<std::string,SwitchFrontend::Ui::Image> icons;
    SwitchFrontend::Ui::Font font;
    std::string folder{Flow::kDefaultGames},picker{ "/" },title,detail;
    std::vector<std::string> dirs;
    enum class Screen {Library,Picker,Options,Message,Memory,Donor,Mods,DeleteConfirm,ExtractDestination,ConfirmUsb,UpdatePicker,Update,Restart,Settings} screen{Screen::Library};
    int extraction_cursor{};
    int selected{},cursor{},folder_cursor{},memory_cursor{},settings_cursor{},donor_cursor{},mods_cursor{},upd_cursor{},delete_cursor{},library_filter{},game_lang{};
    std::string upd_picker{"/"};
    std::vector<std::string> upd_entries;
    std::vector<DonorEntry> donors;
    std::vector<ModEntry> mod_entries;
    std::string donor_reqs;
    std::uint64_t selected_donor{};
    nx2link::MemoryProfile memory{};std::string update_version;uint64_t update_size{};
    bool working{},cancel{},automatic_updates{true},startup_check_pending{true},english{},beta_updates{},opt_sd_saves{true},opt_standin{true},opt_debug_log{},allow_exploit_donors{};unsigned opt_gpu_mb{};float progress{-1};
    std::string update_notice;
    std::size_t message_scroll{};unsigned frames{};
};
}
