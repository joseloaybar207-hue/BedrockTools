#include "chestsight.hpp"
#include "core/GameHooks.hpp"
#include "modules/ModuleRegistry.hpp"
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/client/ClientInstance.hpp>
#include <bedrocktools/sdk/world/Chunk.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <pl/ModMenu.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string_view>
#include <set>
#include <tuple>
#include <vector>

namespace {
using namespace bedrocktools::sdk;
using Clock = std::chrono::steady_clock;
enum Kind : unsigned { Chest=1, Trapped=2, Ender=4, Barrel=8, Shulker=16 };
struct Settings {
    int range=64;
    float opacity=.5f;
    std::string color="#FFFF00";
    unsigned mask=31;
    bool labels=true;
    bool hideOpened=false;
    bool projected3D=true;
    bool filledHighlight=true;
};
struct Hit { glm::vec3 p; unsigned kind; };
struct Camera {
    void* level=nullptr;
    void* dimension=nullptr;
    glm::quat rotation{1,0,0,0};
    glm::vec3 eye{0};
    glm::vec3 player{0};
    float fov=70;
    Clock::time_point orientationAt{}, worldAt{};
};
struct Scan {
    void* level=nullptr;
    void* dimension=nullptr;
    void* region=nullptr;
    glm::vec3 anchor{0};
    int range=0;
    unsigned mask=0;
    std::vector<ChunkPos> columns;
    std::size_t cursor=0;
    std::vector<Hit> hits, pending;
    Clock::time_point next{};
};
std::mutex mutex;
std::atomic_bool active{false};
Settings settings;
Camera camera;
Scan scan;
using GetPlayer = Player*(*)(ClientInstance*);
GetPlayer getPlayer=nullptr;
using GetBlock = const Block*(*)(BlockSource*,const BlockPos&);
GetBlock getBlock=nullptr;
using OpenKey = std::tuple<int,int,int,unsigned>;
std::set<OpenKey> opened;
void* openedLevel=nullptr;
void* openedDimension=nullptr;
struct PendingOpen {
    bool valid=false;
    OpenKey key{};
    Clock::time_point at{};
};
PendingOpen pendingOpen;
void syncOpened(Player* p) {
    void* level=p?p->level():nullptr;
    void* dim=p?p->dimension():nullptr;
    if(!level||!dim||openedLevel!=level||openedDimension!=dim) {
        opened.clear(); pendingOpen={}; openedLevel=level; openedDimension=dim;
    }
}
OpenKey keyOf(BlockPos pos,unsigned k){return {pos.x,pos.y,pos.z,k};}
OpenKey keyOf(const Hit& h){return {int(std::floor(h.p.x)),int(std::floor(h.p.y)),int(std::floor(h.p.z)),h.kind};}

bool finite(glm::vec3 p) { return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z); }
glm::vec3 convert(Vec3 p) { return {p.x,p.y,p.z}; }
float distance2(glm::vec3 a,glm::vec3 b) { auto d=a-b; return glm::dot(d,d); }
unsigned classify(const Block* block) {
    if (!block) return 0;
    // 26.71's SDK supports both owned and borrowed hashed block names.
    std::string_view n=block->fullNameView();
    if (n.starts_with("minecraft:")) n.remove_prefix(10); else return 0;
    if (n=="chest") return Chest;
    if (n=="trapped_chest") return Trapped;
    if (n=="ender_chest") return Ender;
    if (n=="barrel") return Barrel;
    if (n=="shulker_box"||n=="undyed_shulker_box"||n.ends_with("_shulker_box")) return Shulker;
    return 0;
}
const char* containerKindName(unsigned k) {
    switch(k) {case Chest:return "Chest";case Trapped:return "Trapped";case Ender:return "Ender";case Barrel:return "Barrel";default:return "Shulker";}
}
void beginScan(glm::vec3 p,const Settings& cfg) {
    scan.anchor=p; scan.range=cfg.range; scan.mask=cfg.mask; scan.cursor=0;
    scan.pending.clear(); scan.columns.clear();
    const int x0=int(std::floor((p.x-cfg.range)/16)),x1=int(std::floor((p.x+cfg.range)/16));
    const int z0=int(std::floor((p.z-cfg.range)/16)),z1=int(std::floor((p.z+cfg.range)/16));
    for(int x=x0;x<=x1;++x) for(int z=z0;z<=z1;++z) scan.columns.push_back({x,z});
    std::sort(scan.columns.begin(),scan.columns.end(),[&](auto a,auto b){
        return distance2({a.x*16.f+8,p.y,a.z*16.f+8},p)<distance2({b.x*16.f+8,p.y,b.z*16.f+8},p);
    });
}
void readSection(const SubChunkStorage& storage,BlockPos origin,const Settings& cfg) {
    const auto palette=storage.palette();
    if(palette.empty()) return;
    std::vector<unsigned> types; types.reserve(palette.size());
    bool found=false;
    for(auto* b:palette){unsigned k=classify(b)&cfg.mask; types.push_back(k); found|=k!=0;}
    if(!found) return;
    const auto bits=storage.bitsPerElement();
    if(bits>16) return;
    const auto words=bits?storage.packedWords():std::span<const std::uint32_t>{};
    const std::size_t per=bits?32/bits:1;
    const auto mask=bits?(1u<<bits)-1u:0u;
    if(bits&&words.size()<(4096+per-1)/per) return;
    for(std::size_t i=0;i<4096;++i) {
        const auto index=bits?((words[i/per]>>((i%per)*bits))&mask):0u;
        if(index>=types.size()||!types[index]) continue;
        glm::vec3 p{origin.x+float(i>>8)+.5f,origin.y+float(i&15)+.5f,origin.z+float((i>>4)&15)+.5f};
        if(distance2(p,scan.anchor)<=float(cfg.range*cfg.range)&&scan.pending.size()<32768)
            scan.pending.push_back({p,types[index]});
    }
}
void updateScan(BlockSource* region,Player* player,glm::vec3 p,const Settings& cfg) {
    if(scan.level!=player->level()||scan.dimension!=player->dimension()||scan.region!=region) {
        scan={}; scan.level=player->level(); scan.dimension=player->dimension(); scan.region=region;
    }
    const auto now=Clock::now();
    if(scan.range!=cfg.range||scan.mask!=cfg.mask||distance2(p,scan.anchor)>64.f) {
        scan.hits.clear(); beginScan(p,cfg);
    } else if(scan.cursor>=scan.columns.size()&&now>=scan.next) beginScan(p,cfg);
    if(scan.cursor>=scan.columns.size()) return;
    // One chunk column per rendered frame. No requests for remote or unloaded data.
    const auto column=scan.columns[scan.cursor++];
    if(auto* chunk=region->chunk(column)) {
        const int bottom=std::max(int(region->minHeight()),int(std::floor(p.y-cfg.range)));
        const int top=std::min(int(region->maxHeight())-1,int(std::floor(p.y+cfg.range)));
        const int first=int(std::floor(bottom/16.f)),last=int(std::floor(top/16.f));
        const int base=int(std::floor(chunk->min().y/16.f));
        for(int y=first;y<=last;++y) if(auto* section=chunk->primaryStorage(y-base))
            readSection(*section,{column.x*16,y*16,column.z*16},cfg);
    }
    if(scan.cursor==scan.columns.size()){
        scan.hits.swap(scan.pending); scan.pending.clear();
        scan.next=now+std::chrono::milliseconds(350);
    }
}
void clear(const std::string& id) { pl::modmenu::submitDrawCommands(id,std::span<const pl::modmenu::DrawCommand>{}); }
std::uint32_t rgb(const std::string& s) {
    if(s.size()!=7||s[0]!='#') return 0xffff00;
    try {return std::stoul(s.substr(1),nullptr,16)&0xffffffu;}catch(...){return 0xffff00;}
}
float boundedOpacity(float v) {return std::isfinite(v)?std::clamp(v,0.f,1.f):.5f;}
}

ChestSightModule::ChestSightModule():Module("ChestSight","Experimental through-wall container highlights for permitted worlds.") { hideInHudEditor=true; }
void ChestSightModule::onEnable(){
    std::lock_guard lock(mutex);
    scan={}; camera={};
    getPlayer=reinterpret_cast<GetPlayer>(bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ClientInstanceGetLocalPlayer));
    getBlock=reinterpret_cast<GetBlock>(bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::BlockSourceGetBlock));
    // Wait for the next client-update hook before dereferencing world objects.
    pendingOpen={};
    active.store(getPlayer!=nullptr,std::memory_order_release);
}
void ChestSightModule::onDisable(){
    active.store(false,std::memory_order_release);
    std::lock_guard lock(mutex);
    scan={}; camera={}; pendingOpen={}; clear(moduleId);
}
// Observe the existing game hooks; never mutate container data or send extra interactions.
void ChestSightTrackWorld(void* nativeClient){
    std::lock_guard lock(mutex);
    if(!getPlayer) return;
    auto* client=static_cast<ClientInstance*>(nativeClient);
    syncOpened(client?getPlayer(client):nullptr);
}
void ChestSightContainerAttempt(const void* position){
    if(!active.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex);
    pendingOpen={};
    if(!active.load(std::memory_order_relaxed)||!position||!getPlayer||!getBlock) return;
    auto* client=static_cast<ClientInstance*>(bedrocktools::core::gamehooks::clientInstance());
    auto* p=client?getPlayer(client):nullptr;
    syncOpened(p);
    if(!p||!openedLevel||!openedDimension||!p->stateVectorComponent()) return;
    auto* region=client->region();
    if(!region) return;
    BlockPos pos{};
    std::memcpy(&pos,position,sizeof(pos));
    if(pos.y<region->minHeight()||pos.y>=region->maxHeight()) return;
    const auto playerPos=convert(p->position());
    const glm::vec3 center{pos.x+.5f,pos.y+.5f,pos.z+.5f};
    if(!finite(playerPos)||distance2(center,playerPos)>100.f) return;
    const unsigned k=classify(getBlock(region,pos));
    if(k) pendingOpen={true,keyOf(pos,k),Clock::now()};
}
void ChestSightContainerOpened(){
    if(!active.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex);
    if(!active.load(std::memory_order_relaxed)||!getPlayer) return;
    auto* client=static_cast<ClientInstance*>(bedrocktools::core::gamehooks::clientInstance());
    auto* p=client?getPlayer(client):nullptr;
    syncOpened(p);
    if(pendingOpen.valid&&Clock::now()-pendingOpen.at<=std::chrono::seconds(2)){
        if(opened.size()<65536) opened.insert(pendingOpen.key);
    }
    pendingOpen={};
}
void ChestSightCaptureCamera(void* native,void* player){
    if(!active.load(std::memory_order_acquire)||!native||!player) return;
    std::lock_guard lock(mutex);
    if(!active.load(std::memory_order_relaxed)||!getPlayer) return;
    auto* client=static_cast<ClientInstance*>(bedrocktools::core::gamehooks::clientInstance());
    if(!client||getPlayer(client)!=player) return;
    auto* p=static_cast<Player*>(player);
    std::array<float,4> q{};
    std::memcpy(q.data(),static_cast<std::byte*>(native)+offsets::CameraComponent::mOrientation,sizeof(q));
    glm::quat rotation(q[3],q[0],q[1],q[2]);
    float len=glm::dot(rotation,rotation);
    if(!std::isfinite(len)||len<.5f||len>1.5f) return;
    if(camera.level!=p->level()||camera.dimension!=p->dimension()) camera={};
    camera.level=p->level(); camera.dimension=p->dimension();
    camera.rotation=glm::normalize(rotation); camera.orientationAt=Clock::now();
}
void ChestSightCaptureWorld(void* renderer,float fov){
    if(!active.load(std::memory_order_acquire)||!renderer) return;
    std::lock_guard lock(mutex);
    if(!active.load(std::memory_order_relaxed)||!getPlayer) return;
    auto* client=static_cast<ClientInstance*>(bedrocktools::core::gamehooks::clientInstance());
    if(!client||client->levelRenderer()!=renderer) return;
    auto* p=getPlayer(client);
    if(!p||!p->stateVectorComponent()||!p->level()||!p->dimension()) {camera={};scan={};return;}
    auto* region=client->region();
    auto* view=client->levelRenderer()->playerRenderer();
    if(!region||!view) {camera={};scan={};return;}
    syncOpened(p);
    const auto eye=convert(view->cameraPosition()),pos=convert(p->position());
    if(!finite(eye)||!finite(pos)) return;
    if(camera.level!=p->level()||camera.dimension!=p->dimension()) return;
    camera.eye=eye; camera.player=pos;
    if(std::isfinite(fov)&&fov>1&&fov<179) camera.fov=fov;
    camera.worldAt=Clock::now();
    try {updateScan(region,p,pos,settings);}catch(...){scan={};}
}
void ChestSightModule::onFrame(){
    std::lock_guard lock(mutex);
    const auto now=Clock::now();
    if(!active.load(std::memory_order_acquire)||!camera.level||camera.level!=scan.level||camera.dimension!=scan.dimension||
        now-camera.orientationAt>std::chrono::milliseconds(400)||now-camera.worldAt>std::chrono::milliseconds(400)||
        ModuleRegistry::get().keybindBlocked()||settings.opacity<=0){clear(moduleId);return;}
    const auto surface=pl::modmenu::getHudSurfaceSize();
    if(surface.width<=0||surface.height<=0){clear(moduleId);return;}
    const float w=surface.width,h=surface.height;
    const auto projection=glm::perspective(glm::radians(camera.fov),w/h,.05f,1024.f);
    const auto view=glm::mat3_cast(glm::conjugate(camera.rotation));
    const auto col=rgb(settings.color)|(std::uint32_t(std::lround(settings.opacity*255))<<24);
    std::vector<pl::modmenu::DrawCommand> commands;
    std::vector<const Hit*> nearest;
    const auto& hits=scan.hits.empty()?scan.pending:scan.hits;
    for(const auto& hit:hits) if((hit.kind&settings.mask)&&distance2(hit.p,camera.player)<=float(settings.range*settings.range)&&(!settings.hideOpened||!opened.contains(keyOf(hit)))) nearest.push_back(&hit);
    const auto limit=std::min<std::size_t>(nearest.size(),256);
    std::partial_sort(nearest.begin(),nearest.begin()+limit,nearest.end(),[](auto a,auto b){return distance2(a->p,camera.eye)<distance2(b->p,camera.eye);});
    // Far boxes first, near boxes last. The launcher HUD is independent of world depth.
    for(std::size_t i=limit;i>0;--i){
        const auto& hit=*nearest[i-1];
        float x0=w,y0=h,x1=0,y1=0;
        std::array<glm::vec2,8> corners{};
        const bool chestShape=settings.projected3D&&(hit.kind==Chest||hit.kind==Trapped||hit.kind==Ender);
        const float halfXZ=chestShape?0.4375f:0.5f;
        const float upperY=chestShape?0.375f:0.5f;
        bool valid=true;
        for(int c=0;c<8;++c){
            glm::vec3 off{(c&1)?halfXZ:-halfXZ,(c&2)?upperY:-.5f,(c&4)?halfXZ:-halfXZ};
            const auto clip=projection*glm::vec4(view*(hit.p+off-camera.eye),1);
            if(!std::isfinite(clip.w)||clip.w<=.05f){valid=false;break;}
            const float x=(clip.x/clip.w*.5f+.5f)*w,y=(.5f-clip.y/clip.w*.5f)*h;
            if(!std::isfinite(x)||!std::isfinite(y)){valid=false;break;}
            corners[c]={x,y};
            x0=std::min(x0,x);y0=std::min(y0,y);x1=std::max(x1,x);y1=std::max(y1,y);
        }
        if(!valid||x1<=x0||y1<=y0||x0>=w||y0>=h||x1<=0||y1<=0) continue;
        x0=std::clamp(x0,0.f,w);x1=std::clamp(x1,0.f,w);
        y0=std::clamp(y0,0.f,h);y1=std::clamp(y1,0.f,h);
        const float thickness=std::max(1.f,h/450.f);
        auto rect=[&](float x,float y,float rw,float rh){
            if(rw<=0||rh<=0) return;
            pl::modmenu::DrawCommand cmd{};cmd.type=pl::modmenu::DrawCommandType::RectFilled;cmd.x=x;cmd.y=y;cmd.w=rw;cmd.h=rh;cmd.color=col;
            commands.push_back(std::move(cmd));
        };
        if(settings.projected3D){
            // Draw projected geometry in the HUD, independent of the world's depth buffer.
            // Fill only camera-facing faces so transparent surfaces do not stack.
            const auto fillColor=(col&0xffffffu)|(std::uint32_t(std::lround(settings.opacity*255.f*.40f))<<24);
            auto triangle=[&](glm::vec2 a,glm::vec2 b,glm::vec2 c){
                pl::modmenu::DrawCommand cmd{};cmd.type=pl::modmenu::DrawCommandType::TriangleFilled;
                cmd.x=a.x;cmd.y=a.y;cmd.w=b.x;cmd.h=b.y;cmd.x3=c.x;cmd.y3=c.y;cmd.color=fillColor;
                commands.push_back(std::move(cmd));
            };
            auto face=[&](int a,int b,int c,int d){
                // Clip each face to the viewport before triangulating.
                std::vector<glm::vec2> poly{corners[a],corners[b],corners[c],corners[d]};
                for(int side=0;side<4&&!poly.empty();++side){
                    std::vector<glm::vec2> next;
                    auto signedDistance=[&](glm::vec2 p){
                        switch(side){case 0:return p.x;case 1:return w-p.x;case 2:return p.y;default:return h-p.y;}
                    };
                    auto prev=poly.back();float dp=signedDistance(prev);
                    for(auto cur:poly){
                        const float dc=signedDistance(cur);
                        if((dp>=0)!=(dc>=0)) next.push_back(prev+(cur-prev)*(dp/(dp-dc)));
                        if(dc>=0)next.push_back(cur);
                        prev=cur;dp=dc;
                    }
                    poly.swap(next);
                }
                for(std::size_t n=1;n+1<poly.size();++n)triangle(poly[0],poly[n],poly[n+1]);
            };
            if(settings.filledHighlight){
                const auto rel=camera.eye-hit.p;
                if(rel.x < -halfXZ) face(0,2,6,4);
                if(rel.x > halfXZ) face(1,5,7,3);
                if(rel.y < -.5f) face(0,4,5,1);
                if(rel.y > upperY) face(2,3,7,6);
                if(rel.z < -halfXZ) face(0,1,3,2);
                if(rel.z > halfXZ) face(4,6,7,5);
            }
            auto line=[&](glm::vec2 a,glm::vec2 b){
                // Liang-Barsky clipping keeps off-screen edges bounded.
                const auto delta=b-a;
                float lo=0.f,hi=1.f;
                auto clip=[&](float p,float q){
                    if(std::abs(p)<1e-6f)return q>=0.f;
                    const float t=q/p;
                    if(p<0.f)lo=std::max(lo,t);else hi=std::min(hi,t);
                    return lo<=hi;
                };
                if(!clip(-delta.x,a.x)||!clip(delta.x,w-a.x)||!clip(-delta.y,a.y)||!clip(delta.y,h-a.y))return;
                b=a+delta*hi;a+=delta*lo;
                pl::modmenu::DrawCommand cmd{};cmd.type=pl::modmenu::DrawCommandType::Line;
                cmd.x=a.x;cmd.y=a.y;cmd.w=b.x-a.x;cmd.h=b.y-a.y;cmd.size=thickness;cmd.color=col;
                commands.push_back(std::move(cmd));
            };
            // Each bit flips one axis: exactly 12 edges, no duplicates.
            for(int c=0;c<8;++c)for(int bit:{1,2,4})if(!(c&bit))line(corners[c],corners[c|bit]);
        }else{
            if(settings.filledHighlight){
                pl::modmenu::DrawCommand fill{};fill.type=pl::modmenu::DrawCommandType::RectFilled;
                fill.x=x0;fill.y=y0;fill.w=x1-x0;fill.h=y1-y0;
                fill.color=(col&0xffffffu)|(std::uint32_t(std::lround(settings.opacity*255.f*.40f))<<24);
                commands.push_back(std::move(fill));
            }
            rect(x0,y0,x1-x0,thickness);rect(x0,y1-thickness,x1-x0,thickness);
            rect(x0,y0,thickness,y1-y0);rect(x1-thickness,y0,thickness,y1-y0);
        }
        if(settings.labels){
            pl::modmenu::DrawCommand label{};label.type=pl::modmenu::DrawCommandType::Text;label.x=x0;label.y=std::max(0.f,y0-h/36.f);
            label.w=1;label.h=1;label.size=std::max(12.f,h/45.f);label.color=col;
            label.text=std::string(containerKindName(hit.kind))+" "+std::to_string(int(std::lround(std::sqrt(distance2(hit.p,camera.player)))))+"m";
            commands.push_back(std::move(label));
        }
    }
    pl::modmenu::submitDrawCommands(moduleId,commands);
}
void ChestSightModule::loadConfig(const nlohmann::json& j){
    {std::lock_guard lock(mutex);
    settings.range=std::clamp(j.value("range",settings.range),8,64);
    settings.opacity=boundedOpacity(j.value("opacity",settings.opacity));
    settings.color=j.value("color",settings.color);
    settings.labels=j.value("distanceLabels",settings.labels);
    settings.hideOpened=j.value("hideOpenedContainers",settings.hideOpened);
    settings.projected3D=j.value("projected3D",settings.projected3D);
    settings.filledHighlight=j.value("filledHighlight",settings.filledHighlight);
    unsigned mask=0;
    if(j.value("normalChests",bool(settings.mask&Chest)))mask|=Chest;
    if(j.value("trappedChests",bool(settings.mask&Trapped)))mask|=Trapped;
    if(j.value("enderChests",bool(settings.mask&Ender)))mask|=Ender;
    if(j.value("barrels",bool(settings.mask&Barrel)))mask|=Barrel;
    if(j.value("shulkerBoxes",bool(settings.mask&Shulker)))mask|=Shulker;
    settings.mask=mask;}
    Module::loadConfig(j);
}
void ChestSightModule::saveConfig(nlohmann::json& j){
    Module::saveConfig(j);
    std::lock_guard lock(mutex);
    j["range"]=settings.range;j["opacity"]=settings.opacity;j["color"]=settings.color;j["distanceLabels"]=settings.labels;
    j["hideOpenedContainers"]=settings.hideOpened;
    j["projected3D"]=settings.projected3D;j["filledHighlight"]=settings.filledHighlight;
    j["normalChests"]=bool(settings.mask&Chest);j["trappedChests"]=bool(settings.mask&Trapped);j["enderChests"]=bool(settings.mask&Ender);
    j["barrels"]=bool(settings.mask&Barrel);j["shulkerBoxes"]=bool(settings.mask&Shulker);
}
