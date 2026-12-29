#include "direct_connection.h"
#include "video_chunk_assembler.h"
#include "video_recovery_watchdog.h"
#include <windows.h>
#include <atomic>
#include <future>
#include <mutex>
#include <thread>
#include <iostream>
#include <cstring>
using namespace std::chrono_literals;
namespace {
std::vector<std::uint8_t> chunk(std::uint64_t number,bool key){
    remoe::protocol::VideoChunkHeader h;h.flags=key?remoe::protocol::kFrameKey:0;
    h.frame_number=number;h.timestamp_us=number;h.frame_size=3;
    std::vector<std::uint8_t> bytes(sizeof(h)+3);std::memcpy(bytes.data(),&h,sizeof(h));
    bytes[sizeof(h)]=1;bytes[sizeof(h)+1]=2;bytes[sizeof(h)+2]=3;return bytes;
}
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
struct State{
    std::mutex mutex;
    remoe::VideoChunkAssembler assembler;
    remoe::LowLatencyVideoGate gate;
    remoe::VideoRecoveryWatchdog watchdog;
    std::weak_ptr<remoe::WebRtcTransport> host;
    bool initial=false,recovered=false,waiting=false;
    int requests=0;
};
}
int main(){try{
    auto state=std::make_shared<State>();
    std::atomic_bool stop{false};
    const std::uint16_t port=static_cast<std::uint16_t>(45000+GetCurrentProcessId()%10000);
    const std::string key(64,'c');
    remoe::DirectHostListener listener("127.0.0.1",port);
    remoe::WebRtcTransport::Callbacks host_callbacks;
    host_callbacks.on_binary=[state](std::vector<std::uint8_t> bytes){
        if(bytes.size()!=sizeof(remoe::protocol::InputEvent))return;
        remoe::protocol::InputEvent event;std::memcpy(&event,bytes.data(),sizeof(event));
        if(event.type!=remoe::protocol::InputType::RequestKeyFrame)return;
        std::shared_ptr<remoe::WebRtcTransport> host;
        {std::lock_guard lock(state->mutex);if(++state->requests>=3)host=state->host.lock();}
        // Simulate losing the first two recovery key frames entirely. No media
        // packets or user input follow the gap until the third request arrives.
        if(host)(void)host->send_video_binary(chunk(100,true));
    };
    auto host_future=std::async(std::launch::async,[&]{return listener.accept(key,std::move(host_callbacks),[&]{return stop.load();},{remoe::WebRtcTransport::VideoCodec::Av1});});
    remoe::WebRtcTransport::Callbacks client_callbacks;
    client_callbacks.on_video_binary=[state](std::vector<std::uint8_t> bytes){
        std::lock_guard lock(state->mutex);state->watchdog.packet_received();
        auto result=state->assembler.consume(bytes);
        auto decision=state->gate.evaluate(std::move(result.frame),result.loss_detected);
        if (decision.request_key_frame) state->waiting = true;
        if (decision.frame && decision.frame->key_frame) state->waiting = false;
        if(decision.frame){state->watchdog.frame_queued();if(decision.frame->frame_number==0)state->initial=true;if(decision.frame->frame_number==100)state->recovered=true;}
    };
    auto client=remoe::connect_direct("127.0.0.1",port,key,std::move(client_callbacks),10s,{remoe::WebRtcTransport::VideoCodec::Av1});
    std::shared_ptr<remoe::WebRtcTransport> host(host_future.get());
    {std::lock_guard lock(state->mutex);state->host=host;}
    require(host->send_video_binary(chunk(0,true)),"Initial key send failed");
    auto deadline=std::chrono::steady_clock::now()+2s;
    for(;;){bool initial;{std::lock_guard lock(state->mutex);initial=state->initial;}if(initial)break;require(std::chrono::steady_clock::now()<deadline,"Initial frame not delivered");std::this_thread::sleep_for(5ms);}
    require(host->send_video_binary(chunk(2,false)),"Gap frame send failed");
    deadline=std::chrono::steady_clock::now()+6s;
    bool recovered=false;
    while(std::chrono::steady_clock::now()<deadline){
        bool request=false;
        {
            std::lock_guard lock(state->mutex);
            recovered = state->recovered;
            const auto now = remoe::VideoRecoveryWatchdog::Clock::now();
            const auto reason = state->watchdog.timer_reason(state->waiting, now);
            if (!recovered) request = state->watchdog.reserve_request(reason, now);
        }
        if(recovered)break;
        if(request){remoe::protocol::InputEvent event;event.type=remoe::protocol::InputType::RequestKeyFrame;require(client->send_binary({reinterpret_cast<const std::uint8_t*>(&event),sizeof(event)}),"Recovery request send failed");}
        std::this_thread::sleep_for(20ms);
    }
    client->close();host->close();
    int requests;{std::lock_guard lock(state->mutex);requests=state->requests;}
    require(recovered&&requests==3,"Real transport did not recover without reconnection after lost key responses");
    std::cout<<"Real TLS/WebRTC recovery passed: first two keys lost, no further media/input, third timed request recovered\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
