#include "session_host.h"
#include "mono_owned_public_facade.h"
#include "scene_playback.h"
#include "owned_recovery.h"
#include "../../game_integration/game_thread_diagnostics.h"
#include <atomic>
#include <functional>

namespace owned_carrier {
using namespace session_host;
namespace owned=mono_owned;
// Single-flight GameThread dispatch: the hook runs at most one requested action.
class Gate {
    static constexpr unsigned kBusy=1,kClosed=2;std::atomic<unsigned> flags_{0};
public:
    bool TryEnter(){unsigned expected=0;return flags_.compare_exchange_strong(expected,kBusy,std::memory_order_acq_rel);}
    void Leave(){flags_.fetch_and(~kBusy,std::memory_order_release);}
    void Close(){flags_.fetch_or(kClosed,std::memory_order_acq_rel);}
    bool Busy()const{return (flags_.load(std::memory_order_acquire)&kBusy)!=0;}
};
static HMODULE self=nullptr;
static volatile LONG started=0;
static std::atomic<uint32_t> request{0},completed{0};
static std::atomic<bool> calls_ready{false};
static Gate gate;
static Config config;
static owned::Action requested_action=owned::Action::BeginTarget;
static bool completed_ok=false;
static std::string completed_reason;
static owned::Bridge bridge;
static std::filesystem::path caller_directory;
static std::string caller_helper;
static bool Cancelled(){return GetFileAttributesW((ModulePath(self).parent_path()/L"stop.flag").c_str())!=INVALID_FILE_ATTRIBUTES;}
static void CallOwned(owned::Action action){
        // Environment is process-wide. Bind it on the serialized GameThread
        // for every operation, so a rejected second session cannot strand the
        // first session's pending Stop/CheckReleased operations.
    Require(SetEnvironmentVariableW(L"WWPOSER_OWNED_SESSION_DIR",caller_directory.c_str())!=0,"actor session environment binding failed");
    Require(SetEnvironmentVariableA("WWPOSER_EXPECTED_COMPATIBILITY_ID",ww_game_compat::CompatibilityId)!=0,"actor compatibility environment binding failed");
    bridge.Run(caller_helper,action);
}
static bool Invoke(owned::Action action){
    try{CallOwned(action);completed_reason.clear();return true;}
    catch(const std::exception& error){completed_reason=error.what();return false;}
}
static bool MaintainScene(void*){
    // Camera callbacks and explicit managed actions share the same gate. A
    // reentrant camera update during a managed call must not enter Mono again.
    if(!calls_ready.load(std::memory_order_acquire)||!gate.TryEnter())return true;
    struct Leave {~Leave(){gate.Leave();}} leave;
    try{CallOwned(owned::Action::MaintainStage);return true;}catch(...){return false;}
}
static DWORD WINAPI Worker(LPVOID){
    const auto dir=ModulePath(self).parent_path();const auto trial_start=GetTickCount64();
    caller_directory=dir;caller_helper=(dir/kHelper).u8string();
    Json out=Baseline(config);
    bool began=false,loaded=false,shown=false,mmd_started=false,stopped=false,released=false,mmd_restored=false,display_completed=false,preview=false;
    uint64_t display_started=0,display_elapsed=0,display_requested=0;
    std::function<void()> recoveryHeartbeat;
    const auto dispatch=[&](owned::Action action)->bool{
        requested_action=action;const auto current=request.load()+1;request.store(current,std::memory_order_release);
        auto heartbeat=GetTickCount64()+1000;
        while(completed.load(std::memory_order_acquire)!=current){
            PostMessageW(config.window,WM_NULL,0,0);
            if(recoveryHeartbeat&&GetTickCount64()>=heartbeat){recoveryHeartbeat();heartbeat=GetTickCount64()+1000;}
            Sleep(10);
        }
        return completed_ok;
    };
    const auto run=[&](owned::Action action){if(!dispatch(action))throw std::runtime_error(std::string(owned::kActionNames[static_cast<size_t>(action)])+": "+completed_reason);};
    try{
        // The old carrier stays pinned and owns a differently named managed assembly.
        Require(!GetModuleHandleW(L"ownedmmd_lite_observer.dll"),"previous playback runtime is loaded; restart the game after updating Wuwa Poser");
        const auto mmd=ReadJson(dir/L"owned_mmd_config.json");display_requested=mmd.at("duration_ms");
        const auto host=reinterpret_cast<Address>(GetModuleHandleW(nullptr));
        out["compatibility_id"]=ww_game_compat::CompatibilityId;
        Reader threadReader{GetCurrentProcess()};
        uint32_t registeredThread=0;
        uint8_t threadInitialized=0;
        const bool idRead=threadReader.Get(host+ww_game_compat::RegisteredGameThreadIdRva,registeredThread);
        const bool initializedRead=threadReader.Get(host+ww_game_compat::RegisteredGameThreadInitializedRva,threadInitialized);
        const char* threadStatus=!idRead||!initializedRead?"read_failed":
            threadInitialized!=1?"registration_flag_mismatch":
            registeredThread!=config.thread?"thread_id_mismatch":"verified";
        out["game_thread_check"]={{"status",threadStatus},{"window_thread_id",config.thread},
            {"thread_id_rva",Hex(ww_game_compat::RegisteredGameThreadIdRva)},
            {"initialized_rva",Hex(ww_game_compat::RegisteredGameThreadInitializedRva)},
            {"registered_thread_id",idRead?Json(registeredThread):Json(nullptr)},
            {"initialized_flag",initializedRead?Json(threadInitialized):Json(nullptr)}};
        if(std::string_view(threadStatus)!="verified"){
            try{
                MODULEINFO module{};
                if(GetModuleInformation(GetCurrentProcess(),GetModuleHandleW(nullptr),&module,sizeof(module))){
                    const auto read=[&](Address address,void* data,size_t bytes){return threadReader.Read(address,data,bytes);};
                    out["game_thread_check"]["relocation"]=ww_game_thread_diagnostics::Collect(read,host,module.SizeOfImage,config.thread);
                }
            }catch(const std::exception& error){
                out["game_thread_check"]["relocation"]={{"status","error"},{"reason",error.what()}};
            }
            throw std::runtime_error("selected window thread is not registered GameThread");
        }
        calls_ready.store(true,std::memory_order_release);
        run(owned::Action::BeginTarget);began=bridge.BeginEntered();
        std::string loadingReason;
        while(!(loaded=dispatch(owned::Action::CheckLoaded))&&!Cancelled()){
            if(completed_reason!=loadingReason){
                loadingReason=completed_reason;
                ww_report::Save(dir/L"owned_loading_status.json",{{"status","waiting"},{"reason",loadingReason}});
            }
            for(const auto* fatal:{"MissingMethodException","MissingFieldException","TypeLoadException","MethodAccessException"})
                if(loadingReason.find(fatal)!=std::string::npos)throw std::runtime_error(loadingReason);
            Sleep(1000);
        }
        Require(loaded&&!Cancelled(),"owned role did not finish loading");
        run(owned::Action::ShowAtLocal);shown=true;
        auto shownStatus=Baseline(config);shownStatus["show_returned"]=true;ww_report::Save(dir/L"owned_display_shown.json",shownStatus);
        run(owned::Action::CheckLoaded);
        preview=mmd.value("preview",false);
        // A stage preview only stands the actors at their start transforms:
        // no clip, expression, camera, physics or publication hook is installed.
        if(preview){
            const auto count=mmd.at("actors").size();display_started=GetTickCount64();
            while(!Cancelled()){
                Json state={{"schema",3},{"preview",true},{"mode","preview"},{"ready",true},{"session_active",true},{"actor_count",count},{"borrowed_count",0},{"created_count",count},
                    {"seconds",0.0},{"duration_seconds",0.0},{"message","站位预览中：演员已站到设定位置，不播放动作。"}};
                ww_report::Write(dir/L"mmd_status.json",state);Sleep(250);
            }
            display_elapsed=GetTickCount64()-display_started;
        }else{
            scene_playback::Initialize(dir,ReadJson(dir/L"owned_mmd_graph.json"),mmd,host,reinterpret_cast<uint64_t>(config.window));
            Require(scene_playback::InstallSceneMaintenance(&MaintainScene,nullptr),"scene maintenance camera installation failed");
            if(scene_playback::NeedsNative()){
                const auto readyFlag=dir/L"native_inputs_ready.flag";
                while(!std::filesystem::exists(readyFlag)&&!Cancelled()&&!scene_playback::Failed())Sleep(20);
                Require(!Cancelled()&&!scene_playback::Failed()&&std::filesystem::exists(readyFlag),"scene native graph preparation incomplete");
                scene_playback::PrepareNative();
            }
            Require(scene_playback::Install(),"owned MMD publication installation failed");mmd_started=true;
            while(!scene_playback::Ready()&&!scene_playback::Failed()&&!Cancelled())Sleep(10);
            Require(scene_playback::Ready(),"owned MMD publication preflight failed");
            display_started=GetTickCount64();scene_playback::Start();
            auto next_status=display_started;
            auto next_preview=display_started;uint64_t preview_revision=0,preview_frame=0;
            const auto preview_path=dir/L"model_pose.dat";
            while(!scene_playback::Finished()&&!Cancelled()&&!scene_playback::Failed()){
                scene_playback::PollCommands();scene_playback::CheckTimeLimit();
                const auto now=GetTickCount64();
                if(now>=next_preview){scene_playback::SaveModelPreview(preview_path,preview_revision,preview_frame);next_preview=now+30;}
                if(now>=next_status){ww_report::Save(dir/L"mmd_status.json",scene_playback::Status());next_status+=250;}
                Sleep(10);
            }
            display_elapsed=GetTickCount64()-display_started;
            const auto finalState=scene_playback::Status();display_requested=uint64_t(finalState.value("time_limit_seconds",0.0)*1000.0);
            display_completed=finalState.value("time_limit_reached",false)&&!scene_playback::Failed();
        }
    }catch(const std::exception& error){out["reason"]=error.what();}
    began=bridge.BeginEntered();
    // Keep the WH_GETMESSAGE owner and managed dispatch alive throughout
    // recovery. A terminal file would make the installer remove that route.
    owned_recovery::Progress recovery(began);
    std::string recoveryReason;
    recoveryHeartbeat=[&]{
        try{
            auto status=scene_playback::Status();const auto phase=recovery.Current();
            status["mode"]="stopped";status["status"]="restore_pending";status["phase"]="restore_pending";
            status["session_active"]=false;status["restore_requested"]=true;status["restoration_complete"]=false;
            status["native_restoration_complete"]=recovery.native_restored;status["managed_owner_retirement_checked"]=recovery.managed_released;
            status["restore_service_retained"]=true;status["cleanup_complete"]=false;status["recovery_attempts"]=recovery.attempts;
            status["recovery_reason"]=recoveryReason;
            if(out.contains("reason"))status["failure_reason"]=out.at("reason");
            status["message"]=phase==owned_recovery::Phase::Native?"正在等待身体、表情和镜头恢复；恢复服务仍在运行。":
                phase==owned_recovery::Phase::Observers?"正在等待本次原生观察器退出；角色保留到清理完成。":
                phase==owned_recovery::Phase::ManagedStop?"正在移除本次创建的角色；恢复服务仍在运行。":"正在确认角色已从管理器移除；恢复服务仍在运行。";
            ww_report::Write(dir/L"mmd_status.json",status);
        }catch(...){/* Reporting cannot retire the still-needed recovery owner. */}
    };
    while(!recovery.Complete()){
        recoveryHeartbeat();
        try{
            recovery.Advance(GetTickCount64(),
                [&]{const bool ok=scene_playback::CloseAndRestore(GetTickCount64()+1000);if(!ok)recoveryReason="body, expression, camera, or hook restoration remains pending";return ok;},
                [&]{const bool ok=!std::filesystem::exists(dir/L"native_observation_started.flag")||std::filesystem::exists(dir/L"native_observers_restored.flag");
                    if(!ok)recoveryReason="native observation cleanup remains pending";else scene_playback::RevokeTargets();return ok;},
                [&]{run(owned::Action::Stop);return true;},
                [&]{run(owned::Action::CheckReleased);return true;});
        }catch(const std::exception& error){recoveryReason=error.what();}
        if(!recovery.Complete()){
            recovery.Defer(GetTickCount64());recoveryHeartbeat();
            // One attempt per two seconds, with status heartbeats while idle.
            while(GetTickCount64()<recovery.next_attempt_ms){Sleep(250);recoveryHeartbeat();}
        }
    }
    recoveryHeartbeat={};mmd_restored=recovery.native_restored;stopped=!began||recovery.managed_stopped;released=!began||recovery.managed_released;
    out["recovery_attempts"]=recovery.attempts;out["restore_service_retained"]=false;
    if(!recoveryReason.empty())out["last_recovery_issue"]=recoveryReason;
    gate.Close();calls_ready.store(false,std::memory_order_release);
    while(gate.Busy())Sleep(10);
    auto body=scene_playback::Status();
    body["managed_owner_retirement_checked"]=released;body["cleanup_complete"]=recovery.Complete();
    body["restore_service_retained"]=false;body["recovery_attempts"]=recovery.attempts;
    const bool native_input_observed=body.value("native_input_frames",uint64_t(0))>0&&body.value("native_input_error",uint64_t(1))==0;
    const bool body_input_observed=body.value("all_actors_observed",false)&&(!body.value("native_physics",true)||native_input_observed);
    const bool full=preview&&!out.contains("reason")?shown&&mmd_restored&&released:
        shown&&mmd_started&&mmd_restored&&released&&!body.value("failed",true)&&body.value("frames",uint64_t(0))>0&&body_input_observed;
    out["preview"]=preview;
    out["status"]=full?"owned_mmd_retirement_recorded":stopped&&mmd_restored?"owned_mmd_recovered":"owned_mmd_cleanup_unverified";
    out["mmd_started"]=mmd_started;out["mmd_restoration_verified"]=mmd_restored;out["mmd_result"]=body;out["native_input_observed"]=native_input_observed;
    out["managed_owner_retirement_checked"]=released;out["loaded_graph_checked"]=loaded;
    out["display_started_tick_ms"]=display_started;out["display_elapsed_ms"]=display_elapsed;out["display_requested_ms"]=display_requested;out["display_interval_completed"]=display_completed;
    out["duration_ms"]=GetTickCount64()-trial_start;
    // Reports retain the final actor counts and evidence after heavy per-session
    // buffers are released. The DLL and original forwarding targets stay pinned.
    body["retired_payload_released"]=false;
    scene_playback::ReleaseRetiredPayload(body);out["mmd_result"]=body;
    // worker_result.json is the installer's signal that dispatch is closed and drained.
    try{ww_report::Save(dir/L"mmd_status.json",body);ww_report::Save(dir/L"mmd_result.json",body);ww_report::Save(dir/L"worker_result.json",out);}catch(...){return ERROR_WRITE_FAULT;}
    return full?ERROR_SUCCESS:ERROR_INVALID_DATA;
}
}
extern "C" __declspec(dllexport) LRESULT CALLBACK HookProc(int code,WPARAM w,LPARAM l){
    using namespace owned_carrier;
    if(code>=0&&InterlockedCompareExchange(&started,1,0)==0){const auto dir=ModulePath(self).parent_path();
        try{config=ParseConfig(ReadJson(dir/L"session_config.json"));
            HMODULE retained=nullptr;Require(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,reinterpret_cast<LPCWSTR>(&HookProc),&retained),"owned carrier PIN failed");
            const auto worker=CreateThread(nullptr,0,Worker,nullptr,0,nullptr);Require(worker,"owned worker creation failed");CloseHandle(worker);
        }catch(const std::exception& error){gate.Close();auto failed=Baseline(config);failed["reason"]=error.what();ww_report::Write(dir/L"hook_startup_failed.json",failed);}
    }
    if(code>=0&&calls_ready.load(std::memory_order_acquire)&&gate.TryEnter()){
        const auto current=request.load(std::memory_order_acquire);
        if(completed.load(std::memory_order_acquire)<current){completed_ok=Invoke(requested_action);completed.store(current,std::memory_order_release);}
        gate.Leave();
    }
    return CallNextHookEx(nullptr,code,w,l);
}
BOOL WINAPI DllMain(HINSTANCE module,DWORD reason,LPVOID){if(reason==DLL_PROCESS_ATTACH){owned_carrier::self=module;DisableThreadLibraryCalls(module);}return TRUE;}
