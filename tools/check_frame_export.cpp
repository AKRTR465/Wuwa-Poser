// Offline source-track check. Synthetic ticks and sample digests only. No
// attachment, window capture, engine physics or world-space camera calibration.
#define WIN32_LEAN_AND_MEAN
#include "mmd_compile_common.h"
#include "../core_math/third_party/nlohmann/json.hpp"
#include "../playback/frame_export.h"
#include "../playback/vmd_local_clip.h"
#include "../playback/ww_face_clip.h"
#include "../playback/ww_camera_clip.h"
#include <cstdio>

namespace fs=std::filesystem;
namespace play=wwp_playback;
namespace fe=play::frame_export;
using Json=nlohmann::json;

static void Require(bool condition,const char* why){
    if(!condition)throw std::runtime_error(why);
}
static fs::path Checked(const fs::path& dir,const Json& config,const char* key,const char* name){
    Require(config.at(std::string(key)+"_file")==name,"unexpected clip filename");
    const auto file=dir/name;
    Require(wwp_mmd_compile::Sha256(file)==config.at(std::string(key)+"_sha256"),"clip SHA-256 mismatch");
    return file;
}

// Hash the sampled values, not the ordinal. The same instant at two output
// rates must agree even if the frame numbers differ. Repeated poses are valid.
static std::string Digest(const void* data,size_t bytes){
    unsigned char hash[32];
    Require(bytes<=ULONG_MAX && BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,
        (PUCHAR)data,ULONG(bytes),hash,sizeof(hash))>=0,"SHA-256 failed");
    std::string hex;
    for(unsigned char b:hash){
        constexpr char digits[]="0123456789abcdef";
        hex+=digits[b>>4];hex+=digits[b&15];
    }
    return hex;
}
struct Actor {
    uint32_t slot;
    play::local_clip::Clip body;
    play::face::Clip face;
    std::vector<play::local_clip::BoneCommand> bones;
    std::vector<float> weights;

    Json Sample(double seconds){
        Require(play::local_clip::Sample(body,seconds,bones.data(),bones.size()),"body sampling failed");
        Json row={{"slot",slot},{"body",Digest(bones.data(),bones.size()*sizeof(bones[0]))}};
        if(!weights.empty()){
            Require(play::face::SampleWeights(face,seconds,weights.data(),weights.size()),"expression sampling failed");
            row["expression"]=Digest(weights.data(),weights.size()*sizeof(float));
        }
        return row;
    }
};

struct Report {
    HANDLE file;
    explicit Report(const wchar_t* name):file(CreateFileW(name,GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr)){
        Require(file!=INVALID_HANDLE_VALUE,"cannot create report (use a new path)");
    }
    ~Report(){CloseHandle(file);}
    void Write(const Json& row){
        const auto line=row.dump()+"\n";
        DWORD written=0;
        Require(line.size()<=MAXDWORD && WriteFile(file,line.data(),DWORD(line.size()),&written,nullptr) &&
                written==line.size(),"report write failed");
    }
};

static void Run(const fs::path& root,uint32_t fps,const wchar_t* output){
    std::ifstream input(root/"owned_mmd_config.json");
    const Json scene=Json::parse(input);
    Require(scene.at("schema")==3 && scene.at("scope")=="mixed_actor_mmd" &&
            scene.at("actors").is_array(),"expected a prepared multi-actor scene");
    std::vector<Actor> actors;
    std::set<uint32_t> slots;
    double duration=0;
    for(const auto& config:scene.at("actors")){
        if(!config.at("enabled").get<bool>())continue;
        auto& actor=actors.emplace_back();
        actor.slot=config.at("slot").get<uint32_t>();
        const auto relative="actors/"+std::to_string(actor.slot);
        Require(actor.slot && slots.insert(actor.slot).second && config.at("actor_directory")==relative,
                "invalid or repeated actor slot");
        const auto dir=root/relative;
        actor.body=play::local_clip::ReadFile(Checked(dir,config,"local_clip","motion.wwlocal"));
        Require(actor.body.fps==60 && actor.body.bone_count==config.at("bone_count") &&
                actor.body.frame_count==config.at("frame_count"),"body dimensions differ");
        actor.bones.resize(actor.body.bone_count);
        duration=(std::max)(duration,actor.body.duration);
        if(config.at("expression_enabled").get<bool>()){
            actor.face=play::face::ReadClip(Checked(dir,config,"expression_clip","expression.wwexpr"));
            Require(config.at("expected_expression_count")==actor.face.target_count,"expression channels differ");
            actor.weights.resize(actor.face.target_count);
            duration=(std::max)(duration,actor.face.duration);
        }
    }
    const bool camera=scene.at("camera_clip_enabled").get<bool>();
    play::camera_clip::Clip track;
    if(camera){
        track=play::camera_clip::ReadFile(Checked(root,scene,"camera_clip","camera.wwcam"));
        duration=(std::max)(duration,track.duration);
    }
    Require(std::abs(duration-scene.at("duration_seconds").get<double>())<=1e-8,"scene duration differs");
    play::Transport transport;
    Require(transport.SetClip(scene.at("session_epoch").get<uint64_t>(),duration) &&
            transport.PreparePausedStart(),"invalid scene timeline");
    fe::Sequence job(transport.State(),1,fps,actors.size(),camera);
    Report report(output);
    report.Write({{"kind","offline_tracks"},{"schema",1},{"fps",fps},{"frames",job.Count()},
                  {"actors",actors.size()},{"camera_track",camera},{"duration_seconds",duration}});
    while(job.State()!=fe::Phase::Complete){
        const auto ticket=job.Current();
        Require(job.BeginTick(ticket.index,1./fps),"tick rejected");
        const double seconds=job.Sample().seconds;
        Json samples=Json::array();
        for(size_t i=0;i<actors.size();++i){
            samples.push_back(actors[i].Sample(seconds));
            Require(job.ActorReady(ticket,i),"actor receipt rejected");
        }
        Json row={{"frame",ticket.index},{"seconds",seconds},{"actors",std::move(samples)}};
        if(camera){
            play::ww_camera::Frame view;
            Require(play::camera_clip::Sample(track,seconds,{},&view),"camera sampling failed");
            row["camera"]={view.location_ue.x,view.location_ue.y,view.location_ue.z,
                           view.ue_rotator_degrees.x,view.ue_rotator_degrees.y,view.ue_rotator_degrees.z,
                           view.fov_degrees,view.perspective};
            Require(job.CameraReady(ticket),"camera receipt rejected");
        }
        Require(job.RequestOutput(ticket),"incomplete sample");
        report.Write(row);
        Require(job.FinishOutput(ticket,true),"commit rejected");
    }
    report.Write({{"kind","complete"},{"frames",job.Committed()}});
    Require(FlushFileBuffers(report.file)!=0,"report flush failed");
    std::printf("offline tracks: %zu actors, %llu frames at %u fps\n",actors.size(),job.Committed(),fps);
}
int wmain(int argc,wchar_t** argv){
    if(argc!=4 || (std::wcscmp(argv[2],L"30") && std::wcscmp(argv[2],L"60"))){
        std::fprintf(stderr,"usage: check_frame_export PREPARED_DIRECTORY 30|60 NEW_REPORT.jsonl\n");
        return 2;
    }
    try {Run(argv[1],argv[2][0]==L'3'?30u:60u,argv[3]);return 0;}
    catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
