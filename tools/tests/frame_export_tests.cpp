#include "../../playback/frame_export.h"
#include "../../playback/ww_chain_physics.h"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>

using namespace wwp_playback;
using namespace wwp_playback::frame_export;
static void Check(bool ok,const char* why){
    if(!ok){std::cerr<<why<<'\n';std::exit(1);}
}
static PlayerState Start(double seconds=10){
    Transport player;
    Check(player.SetClip(42,seconds) && player.PreparePausedStart(),"paused transport");
    return player.State();
}
static void Reject(PlayerState state,uint32_t fps=60){
    try {Sequence invalid(state,1,fps,1,false);}
    catch(const std::invalid_argument&){return;}
    Check(false,"invalid plan accepted");
}
static std::vector<ww_chain::V> Simulate(uint32_t fps){
    namespace sub=wwp_ue::subtree_rotation;
    ww_chain::Prepared rig;
    rig.count=2;rig.parents={-1,0};
    rig.particles[0].enabled=rig.particles[0].pinned=true;
    rig.particles[0].anchor=0;rig.particles[1].enabled=true;rig.particles[1].anchor=0;
    auto runtime=std::make_unique<ww_chain::Runtime>();
    auto scratch=std::make_unique<ww_chain::Scratch>();
    auto plan=std::make_unique<sub::FixedPlan>();
    std::array<sub::TransformBytes,2> pose{};
    ww_chain::Control control;
    control.enabled=true;control.epoch=42;
    auto solve=[&](uint64_t k){
        for(unsigned i=0;i<2;++i){
            const float transform[12]={0,0,0,1,10.f*i,float(3*std::sin(double(k)/20)),0,0,1,1,1,0};
            static_assert(sizeof(transform)==sizeof(pose[0]),"pose layout");
            std::memcpy(pose[i].data(),transform,sizeof(transform));
        }
        return ww_chain::StepFixed120(rig,control,k,pose.data(),2,runtime.get(),scratch.get(),plan.get());
    };
    Sequence job(Start(),9,fps,1,false);
    uint64_t expected=0;
    std::vector<ww_chain::V> positions;
    for(unsigned n=0;n<10*fps;++n){
        Check(job.BeginTick(n,1./fps),"physics tick");
        const auto range=job.PhysicsSteps();
        Check(range.first==expected && range.end-1==uint64_t(n)*120/fps,"integer physics grid");
        for(;expected<range.end;++expected)Check(solve(expected),"fixed simulation");
        positions.push_back(runtime->position[1]);
        const auto t=job.Current();
        Check(job.ActorReady(t,0) && job.RequestOutput(t),"sample issued");
        Check(job.PhysicsSteps().end==0 && !solve(expected-1) && !solve(expected+1),"reject duplicate and skipped steps");
        Check(job.FinishOutput(t,true),"physics output");
    }
    return positions;
}
int main(){
    const auto slow=Simulate(30),fast=Simulate(60);
    Check(slow[1].z<0,"gravity affects the chain");
    for(size_t n=0;n<slow.size();++n)
        Check(ww_chain::collision::Length(slow[n]-fast[n*2])==0,"identical solver state at common samples");
    auto state=Start();
    Reject(state,0);Reject(state,120);Reject(Start(0));Reject(Start(.001));
    state.loop=true;Reject(state);state=Start();state.speed=.5;Reject(state);
    state=Start();state.mode=PlayerMode::Playing;Reject(state);
    state=Start();state.restore_requested=true;Reject(state);
    // Include binary floating point boundaries where ceil(duration*fps) overcounts.
    for(unsigned ticks=1;ticks<=100000;++ticks){
        const auto initial=Start(ticks/60.);
        Check(Sequence(initial,1,60,1,false).Count()==ticks,"60 Hz count");
        Check(Sequence(initial,1,30,1,false).Count()==(ticks+1)/2,"odd 30 Hz count");
    }
    for(uint32_t fps:{30u,60u}){
        Transport player;
        Check(player.SetClip(42,10) && player.PreparePausedStart(),"setup");
        Sequence job(player.State(),7,fps,2,true);
        for(unsigned n=0;n<10*fps;++n){
            const Ticket t=job.Current();
            Check(t.index==n && job.BeginTick(123+n,1.f/fps),"world tick");
            Check(job.Sample().seconds==double(n)/fps,"absolute sample time");
            Check(!job.ActorReady({41,7,n},0) && !job.ActorReady({42,6,n},0) &&
                  !job.ActorReady({42,7,n+1},0) && !job.ActorReady(t,2),"foreign actor receipt");
            Check(job.ActorReady(t,1) && !job.ActorReady(t,1) && !job.RequestOutput(t),"duplicate actor");
            Check(job.ActorReady(t,0) && !job.RequestOutput(t),"camera must be applied");
            Check(job.CameraReady(t) && !job.CameraReady(t) && !job.FinishOutput(t,true),"no premature output");
            Check(job.RequestOutput(t) && !job.RequestOutput(t),"one output at a time");
            const double wall=n*.5;
            player.Tick(wall);
            job.Timeout({42,6,n});
            Check(!job.FinishOutput({42,6,n},true) && job.Sample().seconds==double(n)/fps,"hold during stall");
            Check(job.FinishOutput(t,true) && !job.FinishOutput(t,true),"commit exactly once");
        }
        job.Cancel();
        Check(job.State()==Phase::Complete && job.Committed()==10*fps &&
              !job.BeginTick(9000,1./fps),"half-open end");
        Check(player.State().mode==PlayerMode::Paused && player.State().seconds==0,"live transport isolated");
    }
    for(double dt:{0.,1./30,std::numeric_limits<double>::quiet_NaN()}){
        Sequence bad(Start(),1,60,1,false);
        Check(!bad.BeginTick(0,dt) && bad.Failure()==Error::WrongDelta,"wrong dt");
    }
    for(int test=0;test<5;++test){
        Sequence job(Start(),5,60,1,false);
        const Ticket t=job.Current();
        Check(job.BeginTick(9,1./60) && job.ActorReady(t,0) && job.RequestOutput(t),"no camera");
        if(test==0)Check(!job.BeginTick(10,1./60) && job.Failure()==Error::ExtraTick,"world moved while pending");
        if(test==1)Check(job.FinishOutput(t,true) && !job.BeginTick(11,1./60) && job.Failure()==Error::TickGap,"missing tick");
        if(test==2){job.Cancel();Check(job.State()==Phase::Cancelled,"cancel");}
        if(test==3){job.Timeout(t);Check(job.Failure()==Error::Timeout,"timeout");}
        if(test==4)Check(!job.FinishOutput(t,false) && job.Failure()==Error::OutputFailed,"write failed");
        Check(!job.FinishOutput(t,true) && !job.BeginTick(10,1./60),"terminal callbacks ignored");
    }
    std::cout<<"frame export: timing, synchronization and cancellation passed\n";
}
