#pragma once
// One owner serializes events on the simulation thread. Capture workers return
// tickets by value. No waits, allocations or file access after construction.
#include "player_transport.h"
#include <stdexcept>
#include <vector>

namespace wwp_playback { namespace frame_export {

struct Ticket {
    uint64_t epoch, run, index;
};
struct PhysicsRange {
    uint64_t first, end; // [first,end) at 120 Hz. Step 0 seeds the initial pose.
};
enum class Phase { AwaitTick, Sampling, AwaitOutput, Complete, Cancelled, Failed };
enum class Error { None, ExtraTick, TickGap, WrongDelta, Timeout, OutputFailed };

// Use a fresh run id for each attempt, even when reusing the same prepared clip.
// The duration comes from the longest compiled track (60 Hz, inclusive end key).
// Output covers [0,duration), so 601 keys at 60 Hz make exactly 600 frames.
class Sequence {
    PlayerState sample_;
    Ticket ticket_;
    uint32_t fps_;
    uint64_t count_=0, last_tick_=0;
    std::vector<uint64_t> actor_seen_;
    size_t pending_=0;
    bool needs_camera_, camera_seen_=false;
    Phase phase_=Phase::AwaitTick;
    Error error_=Error::None;

    bool Matches(Ticket t) const noexcept {
        return t.epoch==ticket_.epoch && t.run==ticket_.run && t.index==ticket_.index;
    }
    bool Fail(Error reason) noexcept {
        phase_=Phase::Failed;
        error_=reason;
        return false;
    }
public:
    Sequence(const PlayerState& initial,uint64_t run,uint32_t fps,size_t actors,bool camera)
        :sample_(initial),ticket_{initial.clip_epoch,run,0},fps_(fps),needs_camera_(camera) {
        const double seconds=initial.duration_seconds;
        if(!initial.clip_epoch || !run || !actors || (fps!=30 && fps!=60) ||
           initial.mode!=PlayerMode::Paused || initial.seconds!=0 || initial.restore_requested ||
           initial.speed!=1 || initial.loop || initial.preview_end!=0 || initial.time_limit_seconds!=0 ||
           !std::isfinite(seconds) || seconds<=0 || seconds>10000000)
            throw std::invalid_argument("export requires a paused, unbounded 1x clip at zero and 30 or 60 fps");
        const auto ticks=uint64_t(std::llround(seconds*60));
        if(!ticks || std::abs(seconds-double(ticks)/60)>1e-8)
            throw std::invalid_argument("export duration must lie on the compiled 60 Hz grid");
        count_=(ticks*fps+59)/60;
        actor_seen_.resize(actors);
    }
    Sequence(const Sequence&)=delete;
    Sequence& operator=(const Sequence&)=delete;
    Phase State() const noexcept {return phase_;}
    Error Failure() const noexcept {return error_;}
    uint64_t Count() const noexcept {return count_;}
    uint64_t Committed() const noexcept {return ticket_.index;}
    Ticket Current() const noexcept {return ticket_;}
    const PlayerState& Sample() const noexcept {return sample_;}
    PhysicsRange PhysicsSteps() const noexcept {
        if(phase_!=Phase::Sampling)return {0,0};
        const uint64_t stride=120/fps_;
        return {ticket_.index ? (ticket_.index-1)*stride+1 : 0,ticket_.index*stride+1};
    }

    // Must be called for *every* world update, never just once per screenshot.
    // Multiple actors observing the same update use Sample(), not another Tick.
    bool BeginTick(uint64_t world_tick,double delta) noexcept {
        if(phase_==Phase::Sampling || phase_==Phase::AwaitOutput)return Fail(Error::ExtraTick);
        if(phase_!=Phase::AwaitTick)return false;
        if(ticket_.index && (last_tick_==UINT64_MAX || world_tick!=last_tick_+1))return Fail(Error::TickGap);
        if(!std::isfinite(delta) || std::abs(delta-1./fps_)>1e-7)return Fail(Error::WrongDelta);
        last_tick_=world_tick;
        sample_.seconds=double(ticket_.index)/fps_;
        ++sample_.revision;
        pending_=actor_seen_.size();
        camera_seen_=false;
        phase_=Phase::Sampling;
        return true;
    }
    // Dense actor index in the immutable enabled list. Acknowledge only after
    // body, optional face/gaze and any required physics have all consumed t.
    bool ActorReady(Ticket t,size_t index) noexcept {
        if(phase_!=Phase::Sampling || !Matches(t) || index>=actor_seen_.size() ||
           actor_seen_[index]==t.index+1)return false;
        actor_seen_[index]=t.index+1;
        --pending_;
        return true;
    }
    bool CameraReady(Ticket t) noexcept {
        if(phase_!=Phase::Sampling || !Matches(t) || !needs_camera_ || camera_seen_)return false;
        camera_seen_=true;
        return true;
    }
    bool RequestOutput(Ticket t) noexcept {
        if(phase_!=Phase::Sampling || !Matches(t) || pending_ || (needs_camera_ && !camera_seen_))return false;
        phase_=Phase::AwaitOutput;
        return true;
    }
    // Commit only after the output owns the sample (e.g. copied pixels).
    bool FinishOutput(Ticket t,bool success) noexcept {
        if(phase_!=Phase::AwaitOutput || !Matches(t))return false;
        if(!success)return Fail(Error::OutputFailed);
        phase_=++ticket_.index==count_ ? Phase::Complete : Phase::AwaitTick;
        return true;
    }
    void Timeout(Ticket t) noexcept {
        if(Matches(t) && (phase_==Phase::Sampling || phase_==Phase::AwaitOutput))Fail(Error::Timeout);
    }
    void Cancel() noexcept {
        if(phase_==Phase::AwaitTick || phase_==Phase::Sampling || phase_==Phase::AwaitOutput)
            phase_=Phase::Cancelled;
    }
};
}} // namespace wwp_playback::frame_export
