#pragma once
// Bind the public Mono exports and the helper's static entries once.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include "owned_recovery.h"
#include "../../generated/GameCompat.generated.h"
#include "../../../playback/ue_memory.h"

namespace mono_owned {
using ue_memory::Require;
struct Assembly;struct Image;struct Klass;struct Method;struct Object;
enum class Action:size_t {BeginTarget,CheckLoaded,ShowAtLocal,Stop,CheckReleased,MaintainStage};
inline constexpr std::array<const char*,6> kActionNames={"BeginTarget","CheckLoaded","ShowAtLocal","Stop","CheckReleased","MaintainStage"};
class Bridge {
    owned_recovery::InvocationBoundary entry_;
    Object* (__cdecl* invoke_)(Method*,void*,void**,Object**)=nullptr;
    Object* (__cdecl* exception_text_)(Object*,Object**)=nullptr;
    char* (__cdecl* utf8_)(Object*)=nullptr;
    void (__cdecl* free_)(void*)=nullptr;
    std::array<Method*,6> methods_{};Method* bind_session_=nullptr;
    template<class F>static F Export(HMODULE module,const char* name){const auto entry=GetProcAddress(module,name);Require(entry,"public Mono export unavailable");return reinterpret_cast<F>(entry);}
    void Bind(const std::string& helper){
        if(bind_session_)return;
        const auto module=GetModuleHandleW(ww_game_compat::MonoRuntimeModuleWide);Require(module,"Mono runtime unavailable");
        const auto open=Export<Assembly* (__cdecl*)(const char*,int32_t*)>(module,ww_game_compat::MonoExportAssemblyOpen);
        const auto image=Export<Image* (__cdecl*)(Assembly*)>(module,ww_game_compat::MonoExportAssemblyGetImage);
        const auto find_class=Export<Klass* (__cdecl*)(Image*,const char*,const char*)>(module,ww_game_compat::MonoExportClassFromName);
        const auto find_method=Export<Method* (__cdecl*)(Klass*,const char*,int32_t)>(module,ww_game_compat::MonoExportClassGetMethodFromName);
        invoke_=Export<Object* (__cdecl*)(Method*,void*,void**,Object**)>(module,ww_game_compat::MonoExportRuntimeInvoke);
        exception_text_=reinterpret_cast<decltype(exception_text_)>(GetProcAddress(module,"mono_object_to_string"));
        utf8_=reinterpret_cast<decltype(utf8_)>(GetProcAddress(module,"mono_string_to_utf8"));
        free_=reinterpret_cast<decltype(free_)>(GetProcAddress(module,"mono_free"));
        int32_t status=-1;const auto assembly=open(helper.c_str(),&status);Require(assembly&&status==0,"owned helper open failed");
        const auto klass=find_class(image(assembly),"WwPoser.ScenePlayback","ManagedBridge");Require(klass,"owned helper class unavailable");
        for(size_t i=0;i<methods_.size();++i){methods_[i]=find_method(klass,kActionNames[i],0);Require(methods_[i],"loaded actor helper lacks a required action; restart the game once for this version");}
        // Mono can retain a helper from an earlier package with identical
        // action names. Require the current handshake before acquiring actors.
        const auto compatibility=find_method(klass,"VerifyCompatibilityId",0);
        Require(compatibility,"loaded actor helper lacks compatibility verification; restart the game once");
        const auto bind_session=find_method(klass,"BindSession",0);Require(bind_session,"loaded owned helper lacks session isolation; restart the game once");
        Call(compatibility,"loaded actor helper uses a different compatibility configuration; restart the game after updating Wuwa Poser");
        bind_session_=bind_session;
    }
    void Call(Method* method,const char* failure="owned helper raised managed exception"){
        Object* exception=nullptr;invoke_(method,nullptr,nullptr,&exception);
        if(!exception)return;
        std::string detail;
        if(exception_text_&&utf8_&&free_){
            Object* formattingException=nullptr;
            if(auto* message=exception_text_(exception,&formattingException);message&&!formattingException){
                if(char* text=utf8_(message)){detail=text;free_(text);}
            }
        }
        throw std::runtime_error(std::string(failure)+(detail.empty()?"":": "+detail));
    }
public:
    bool BeginEntered()const noexcept{return entry_.begin_entered;}
    void Run(const std::string& helper,Action action){
        // Same-session binding is idempotent. Another live session rejects
        // here, before its owners could receive this caller's Stop action.
        // Once that session has recovered, an empty rejected caller can bind
        // and complete its own cleanup without retaining a dead-end worker.
        entry_.Run(action==Action::BeginTarget,[&]{Bind(helper);},[&]{Call(bind_session_);},[&]{Call(methods_[static_cast<size_t>(action)]);});
    }
};
}
