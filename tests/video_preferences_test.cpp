#include "video_preferences.h"
#include "video_preferences_controls.h"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>
#include <stdexcept>
#include <thread>
namespace fs=std::filesystem;
using remoe::VideoPreferences;
namespace {
void require(bool value,const char* message) { if(!value)throw std::runtime_error(message); }
struct Scratch {
    fs::path path=fs::temp_directory_path()/(L"remoe-video-settings-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    Scratch(){require(fs::create_directory(path),"Temporary test directory already exists");}
    ~Scratch(){std::error_code error;fs::remove_all(path,error);}
};
std::vector<unsigned char> read_bytes(const fs::path& path){std::ifstream file(path,std::ios::binary);return {(std::istreambuf_iterator<char>(file)),{}};}
void write_bytes(const fs::path& path,const std::vector<unsigned char>& bytes){std::ofstream file(path,std::ios::binary|std::ios::trunc);file.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());}
void check_crc(std::vector<unsigned char>& bytes){std::uint32_t hash=2166136261u;for(std::size_t i=0;i<bytes.size()-4;++i){hash^=bytes[i];hash*=16777619u;}for(int i=0;i<4;++i)bytes[bytes.size()-4+i]=static_cast<unsigned char>(hash>>(8*i));}
void child_verify(const fs::path& path){
    std::wstring exe(32768,L'\0');exe.resize(GetModuleFileNameW(nullptr,exe.data(),exe.size()));
    std::wstring command=L"\""+exe+L"\" --verify \""+path.wstring()+L"\"";
    STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
    require(CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&process)!=FALSE,"Could not run restart verification child");
    const DWORD wait=WaitForSingleObject(process.hProcess,5000);DWORD code=1;
    if(wait==WAIT_TIMEOUT)TerminateProcess(process.hProcess,1);else GetExitCodeProcess(process.hProcess,&code);
    CloseHandle(process.hThread);CloseHandle(process.hProcess);
    require(wait==WAIT_OBJECT_0 && code==0,"Fresh process did not restore all six settings");
}
void controls_roundtrip(const VideoPreferences& value){
    HWND parent=CreateWindowExW(0,L"STATIC",L"hidden preferences test",WS_OVERLAPPED,0,0,320,200,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    require(parent!=nullptr,"Could not create test controls parent");
    auto edit=[&]{return CreateWindowExW(0,L"EDIT",L"",WS_CHILD,0,0,30,20,parent,nullptr,GetModuleHandleW(nullptr),nullptr);};
    const HWND fixed=CreateWindowExW(0,L"BUTTON",L"",WS_CHILD|BS_AUTOCHECKBOX,0,0,30,20,parent,nullptr,GetModuleHandleW(nullptr),nullptr);
    remoe::VideoPreferenceControls controls{edit(),edit(),edit(),fixed,edit(),edit()};
    remoe::apply_video_preferences(controls,value);
    const auto restored=remoe::read_video_preferences(controls);
    const bool enabled=IsWindowEnabled(controls.quality)!=FALSE;
    SetWindowTextW(controls.fps,L"241");bool rejected=false;
    try{(void)remoe::read_video_preferences(controls);}catch(...){rejected=true;}
    DestroyWindow(parent);
    require(restored==value && enabled==value.fixed_quality && rejected,"Control restoration/validation mismatch");
}
}
int wmain(int argc,wchar_t** argv){
    try{
        const VideoPreferences bitrate{30,4,75,false,31,32};
        const VideoPreferences quality{144,88,60,true,19,192};
        if(argc==3 && std::wstring_view(argv[1])==L"--verify")return remoe::load_video_preferences(fs::path(argv[2]))==quality?0:2;
        Scratch scratch;
        const fs::path path=scratch.path/L"视频质量.bin";
        require(remoe::load_video_preferences(path)==VideoPreferences{},"Missing config did not use defaults");
        require(remoe::save_video_preferences(path,bitrate) && remoe::load_video_preferences(path)==bitrate,"Bitrate mode did not persist");
        require(remoe::save_video_preferences(path,quality) && remoe::load_video_preferences(path)==quality,"Fixed quality mode did not persist");
        child_verify(path);
        controls_roundtrip(bitrate);controls_roundtrip(quality);
        for(int field=0;field<6;++field){
            auto bad=quality;
            if(field==0)bad.fps=241;if(field==1)bad.bitrate_mbps=1001;if(field==2)bad.scale_percent=9;if(field==3)bad.quality=52;if(field==4)bad.audio_bitrate_kbps=5;if(field==5)bad.audio_bitrate_kbps=511;
            require(!remoe::save_video_preferences(path,bad) && remoe::load_video_preferences(path)==quality,"Invalid values replaced last good config");
        }
        auto valid=read_bytes(path);
        require(valid.size()==36,"Settings record has unexpected size");
        auto legacy=valid; legacy.resize(32); legacy[4]=1; check_crc(legacy); write_bytes(path,legacy);
        auto migrated=quality; migrated.audio_bitrate_kbps=96;
        require(remoe::load_video_preferences(path)==migrated,"Legacy settings did not preserve video and default audio");
        write_bytes(path,valid);
        for(int fault=0;fault<7;++fault){
            auto corrupt=valid;
            if(fault==0)corrupt.resize(8);
            if(fault==1)corrupt.push_back(0);
            if(fault==2)corrupt[8]^=1;
            if(fault==3){corrupt[4]=99;check_crc(corrupt);}
            if(fault==4){corrupt[20]=2;check_crc(corrupt);}
            if(fault==5){corrupt[24]=255;check_crc(corrupt);}
            if(fault==6){corrupt[28]=0;corrupt[29]=0;check_crc(corrupt);}
            write_bytes(path,corrupt);
            require(remoe::load_video_preferences(path)==VideoPreferences{},"Corrupt/unknown/out-of-range config did not fall back");
        }
        require(remoe::save_video_preferences(path,quality),"Could not recover after corrupt file");
        HANDLE locked=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
        require(locked!=INVALID_HANDLE_VALUE,"Could not lock config for fault injection");
        const bool failed=!remoe::save_video_preferences(path,bitrate);CloseHandle(locked);
        require(failed && remoe::load_video_preferences(path)==quality,"Failed replace damaged last valid settings");
        const fs::path directory=scratch.path/L"not-a-file";fs::create_directory(directory);
        require(!remoe::save_video_preferences(directory,bitrate),"Directory accepted as settings file");
        require(remoe::load_video_preferences(directory)==VideoPreferences{},"Unreadable settings did not fall back");
        require(remoe::save_video_preferences(path,VideoPreferences{1,1,10,true,1,6}),"Lower boundary rejected");
        require(remoe::save_video_preferences(path,VideoPreferences{240,1000,100,false,51,510}),"Upper boundary rejected");
        std::cout<<"Video settings passed: six fields with v1 migration, fresh process, real controls, corruption, bounds, failed-save preservation\n";
        return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
