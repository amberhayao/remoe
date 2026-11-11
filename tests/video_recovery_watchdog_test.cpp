#include "video_recovery_watchdog.h"
#include "video_chunk_assembler.h"
#include <stdexcept>
#include <iostream>
using namespace std::chrono_literals;
namespace {
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
remoe::ReassembledVideoFrame frame(std::uint64_t number,bool key){return {{1,2,3},number,number,key};}
}
int main(){try{
    using Watch=remoe::VideoRecoveryWatchdog;
    const Watch::Time zero{};
    Watch watch(zero);
    require(!watch.needs_recovery(true,zero+999ms),"Startup request storm");
    require(watch.needs_recovery(true,zero+1s),"Missing initial key never retried");
    require(watch.reserve_request(zero+1s),"First retry suppressed");
    require(!watch.reserve_request(zero+1999ms),"Request rate exceeded one per second");
    require(watch.reserve_request(zero+2s),"Second retry missing");
    watch.frame_queued(zero+2s);
    require(!watch.needs_recovery(false,zero+4999ms),"Healthy video treated as frozen too early");
    require(watch.needs_recovery(false,zero+5s),"No-packet silence did not trigger refresh");
    // Lose the first requested key and two retries; the gate's packet hints
    // remain one-shot, but the independent timer must still recover the stream.
    remoe::LowLatencyVideoGate gate;
    Watch recovery(zero);
    require(gate.evaluate(frame(0,true)).frame.has_value(),"Initial key rejected");
    recovery.frame_queued(zero);
    auto loss=gate.evaluate(frame(2,false));
    require(loss.request_key_frame && gate.waiting_for_key_frame(),"Loss did not enter key wait");
    require(recovery.reserve_request(zero+10ms),"Immediate packet hint missing");
    int retries=0;bool recovered=false;
    for(int tick=1;tick<=80;++tick){
        auto now=zero+std::chrono::milliseconds(tick*100);
        if(tick%2==0 && !recovered){
            recovery.packet_received(now);
            auto delta=gate.evaluate(frame(2+tick,false));
            require(!delta.frame && !delta.request_key_frame,"Gate accepted damaged deltas");
        }
        if(recovery.needs_recovery(gate.waiting_for_key_frame(),now) && recovery.reserve_request(now)){
            if(++retries==3){
                auto key=gate.evaluate(frame(1000,true));
                require(key.frame.has_value(),"Retried key did not recover gate");
                recovery.frame_queued(now);recovered=true;
            }
        }
        if(recovered){auto healthy=gate.evaluate(frame(1000+tick,true));if(healthy.frame)recovery.frame_queued(now);}
    }
    require(recovered && retries==3,"Dropped recovery keys caused permanent wait or retry storm");
    Watch silent(zero);int requests=0;
    for(int tick=0;tick<=100;++tick){auto now=zero+std::chrono::milliseconds(tick*100);if(silent.needs_recovery(false,now)&&silent.reserve_request(now))++requests;}
    require(requests==8,"Timer-only silent-video recovery missing or unbounded");
    Watch queue(zero);queue.frame_queued(zero);
    require(queue.needs_recovery(true,zero+100ms),"Decoder queue wait ignored");
    require(queue.reserve_request(zero+100ms),"Queue recovery missing");
    require(!queue.reserve_request(zero+200ms),"Gate/queue requests bypassed shared limiter");
    require(queue.needs_recovery(true,zero+1100ms)&&queue.reserve_request(zero+1100ms),"Queue recovery was one-shot");
    Watch healthy(zero);
    for(int second=0;second<3600;++second){auto now=zero+std::chrono::seconds(second);healthy.packet_received(now);healthy.frame_queued(now);require(!healthy.needs_recovery(false,now),"Healthy hour-long session spuriously recovered");}
    std::cout<<"Video recovery passed: lost keys, silent media, queue wait, rate limit, hour-long healthy timeline\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
