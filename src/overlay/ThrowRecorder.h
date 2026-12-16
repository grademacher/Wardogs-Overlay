#pragma once
// Live check of the grenade path preview: follows your own thrown frag from
// the positions the motion reads already deliver, and compares its real
// flight with the arc the overlay drew. Render thread only; no reads.
//
// Times are the overlay's read times (the game clock is read only every few
// frames), so a sample's time can be a read period late. The comparisons
// measure distance to a path, not to a point at a time, so that jitter
// doesn't count as a miss.
#include "overlay/ThrowArc.h"
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace Wardogs::ThrowArc {
struct AimSample{double t{};Camera cam{};Vector ownerVelocity{};double groundZ{};};
struct TrackSample{double t{};Vector p{};};

// Quadratic fit p(t)=a+b*u+c*u^2, u=t-t0, per axis.
struct Quadratic{
    double t0{};Vector a{},b{},c{};bool ok=false;
    Vector At(double t) const{const double u=t-t0;return a+b*u+c*(u*u);}
    Vector Velocity(double t) const{return b+c*(2*(t-t0));}
    static Quadratic Fit(const std::vector<TrackSample>& s,std::size_t from,std::size_t to){
        Quadratic q;if(to<=from||to-from<3)return q;
        q.t0=s[from].t;
        double m[3][3]{},r[3][3]{}; // normal matrix, right-hand side per axis
        for(std::size_t i=from;i<to;i++){
            const double u=s[i].t-q.t0,f[3]={1,u,u*u};const double p[3]={s[i].p.x,s[i].p.y,s[i].p.z};
            for(int j=0;j<3;j++){for(int k=0;k<3;k++)m[j][k]+=f[j]*f[k];for(int ax=0;ax<3;ax++)r[ax][j]+=f[j]*p[ax];}
        }
        // Cramer's rule on the 3x3 normal matrix.
        auto det=[](const double x[3][3]){return x[0][0]*(x[1][1]*x[2][2]-x[1][2]*x[2][1])-x[0][1]*(x[1][0]*x[2][2]-x[1][2]*x[2][0])+x[0][2]*(x[1][0]*x[2][1]-x[1][1]*x[2][0]);};
        const double d=det(m);if(!std::isfinite(d)||std::fabs(d)<1e-18)return q;
        double sol[3][3]; // [axis][coefficient]
        for(int ax=0;ax<3;ax++)for(int col=0;col<3;col++){
            double x[3][3];for(int j=0;j<3;j++)for(int k=0;k<3;k++)x[j][k]=k==col?r[ax][j]:m[j][k];
            sol[ax][col]=det(x)/d;}
        q.a={sol[0][0],sol[1][0],sol[2][0]};q.b={sol[0][1],sol[1][1],sol[2][1]};q.c={sol[0][2],sol[1][2],sol[2][2]};
        q.ok=q.a.Valid(1e9)&&q.b.Valid(1e9)&&q.c.Valid(1e9);return q;
    }
};
inline double SegmentDistance(Vector p,Vector a,Vector b){
    const Vector ab=b-a;const double l=ab.x*ab.x+ab.y*ab.y+ab.z*ab.z;
    double f=l>0?((p.x-a.x)*ab.x+(p.y-a.y)*ab.y+(p.z-a.z)*ab.z)/l:0;f=std::clamp(f,0.,1.);
    return (p-(a+ab*f)).Length();
}
// Distance from p to a path given as points every `step` seconds from time
// `start`, looking only within +-window seconds of time t.
inline double PathDistance(const std::vector<Vector>& path,double start,double step,Vector p,double t,double window){
    if(path.size()<2)return 1e30;
    const long long n=(long long)path.size();
    long long i0=(long long)std::floor((t-window-start)/step),i1=(long long)std::ceil((t+window-start)/step);
    i0=std::clamp(i0,0LL,n-2);i1=std::clamp(i1,i0+1,n-1);
    double best=1e30;for(long long i=i0;i<i1;i++)best=std::min(best,SegmentDistance(p,path[i],path[i+1]));
    return best;
}
// The flight from a launch, every Detail::SubStep seconds, for `seconds`.
inline std::vector<Vector> FlightPath(const Camera& cam,const ArcParams& prm,double seconds){
    std::vector<Vector> out;Vector p,v;Launch(cam,prm,p,v);
    if(!p.Valid()||!v.Valid()||!(seconds>0))return out;
    const int n=int(std::min(seconds,10.)/Detail::SubStep)+1;out.reserve(std::size_t(n)+1);out.push_back(p);
    for(int i=0;i<n;i++){FlightStep(prm,p,v,Detail::SubStep);out.push_back(p);}
    return out;
}

struct ThrowReport{
    int n{};std::size_t samples{};double span{},firstGap{},firstDistance{};
    bool analysed=false;std::string why; // why not, when !analysed
    double rmsOver=1e30,rmsUnder=1e30;ThrowMode mode=ThrowMode::Overhand;double releaseLag{};
    Arc drawn,fitted;           // the overhand arc drawn at release; the fitted mode's arc
    bool bounced=false;Vector contact{};double contactSpread{};bool rested=false;Vector rest{};
    // Burst: the grenade stopped dead while still moving fast (an exploded
    // grenade stays frozen where it burst until the game removes it).
    bool burst=false;double burstAfter{},burstSpeed{},burstOffPath=-1;
    double missH{},missZ{},missFittedH{},missFittedZ{};
    double speed{},speedPredicted{},pitch{},pitchPredicted{},startOff{},extrapolated{};
    double flightSpan{},gravity{},damping{};
    std::vector<std::string> Lines() const{
        std::vector<std::string> out;char b[400];
        auto v=[](Vector p){char s[64];std::snprintf(s,sizeof s,"(%.0f, %.0f, %.0f)",p.x,p.y,p.z);return std::string(s);};
        auto end=[](ArcEnd e){return e==ArcEnd::Hit?"hit":e==ArcEnd::Fallback?"feet-height fallback":e==ArcEnd::Fuse?"fuse":"time limit";};
        std::snprintf(b,sizeof b,"Throw %d: %zu samples over %.2f s, first seen %.0f cm from the camera %.2f s after the last aim",n,samples,span,firstDistance,firstGap);out.push_back(b);
        if(!analysed){out.push_back("Throw "+std::to_string(n)+": not analysed: "+why);return out;}
        std::snprintf(b,sizeof b,"Throw %d: path fit overhand %.0f cm rms, underhand %.0f cm rms -> %s, released %.2f s before first seen%s",n,rmsOver,rmsUnder,
            mode==ThrowMode::Underhand?"underhand":"overhand",releaseLag,std::min(rmsOver,rmsUnder)>100?" (poor fit: not your throw, or the first part was missed)":"");out.push_back(b);
        const std::string actual=bounced?"first bounce "+v(contact)+" +-"+std::to_string(int(std::lround(contactSpread)))+" cm":burst?"burst in the air at "+v(contact):"no bounce seen, last "+v(contact);
        std::snprintf(b,sizeof b,"Throw %d: drawn (overhand) %s at %s | actual %s | %s %.2f m horizontal, %+.0f cm height",n,end(drawn.how),v(drawn.end).c_str(),actual.c_str(),
            burst&&!bounced?"no landing to compare, end to burst":"miss",missH/100,missZ);out.push_back(b);
        if(mode==ThrowMode::Underhand){std::snprintf(b,sizeof b,"Throw %d: underhand prediction %s at %s | miss %.2f m horizontal, %+.0f cm height",n,end(fitted.how),v(fitted.end).c_str(),missFittedH/100,missFittedZ);out.push_back(b);}
        std::snprintf(b,sizeof b,"Throw %d: launch speed %.0f vs predicted %.0f cm/s (%+.1f%%), pitch %.1f vs %.1f deg, start point %.0f cm from predicted (fit extrapolated %.2f s back)",n,speed,speedPredicted,
            speedPredicted>0?(speed/speedPredicted-1)*100:0.,pitch,pitchPredicted,startOff,extrapolated);out.push_back(b);
        std::snprintf(b,sizeof b,"Throw %d: flight fit over %.2f s: gravity %.0f cm/s2, damping %.3f /s%s",n,flightSpan,gravity,damping,flightSpan<.3?" (too short to trust)":"");out.push_back(b);
        if(burst){
            std::snprintf(b,sizeof b,"Throw %d: burst %s at %s, %.2f s after first seen, moving %.0f cm/s (cooked); fuse can't be read, so the arc showed the full flight",n,bounced?"after landing":"in the air",v(rest).c_str(),burstAfter,burstSpeed);out.push_back(b);
            if(burstOffPath>=0){std::snprintf(b,sizeof b,"Throw %d: the %s flight passes %.0f cm from the burst point at that time",n,mode==ThrowMode::Underhand?"underhand":"overhand",burstOffPath);out.push_back(b);}
        }
        else if(rested){std::snprintf(b,sizeof b,"Throw %d: came to rest at %s",n,v(rest).c_str());out.push_back(b);}
        return out;
    }
};

namespace RecorderDetail{
// Timing slack when comparing a sample with a path: the release is only
// known to a frame and a read can be a game tick late.
constexpr double Window=.05;
// A bounce turns the flight direction by tens of degrees between two
// samples; free flight turns it 1-2 degrees per tick. The direction from one
// sample to the next doesn't depend on the samples' times.
constexpr double BounceDeg=8,MinStepCm=5;
// A grenade stopping dead from at least this speed before any bounce burst in
// the air (seen live: cooked frags froze mid-flight at 1-2 s). A burst after
// landing is not told apart from a rest.
constexpr double BurstCmS=500;
// Index k of the first sample after a bounce: the step into s[k] turns from
// the step before it; the contact is about s[k-1]. s.size() if none.
inline std::size_t FirstBounce(const std::vector<TrackSample>& s){
    Vector prev{};bool have=false;
    for(std::size_t k=1;k<s.size();k++){
        const Vector d=s[k].p-s[k-1].p;const double l=d.Length();
        if(l<MinStepCm)continue;
        const Vector u=d*(1/l);
        if(have){
            const double c=std::clamp(u.x*prev.x+u.y*prev.y+u.z*prev.z,-1.,1.);
            if(std::acos(c)/Detail::Rad>BounceDeg)return k;
        }
        prev=u;have=true;
    }
    return s.size();
}
}

inline ThrowReport AnalyzeThrow(int n,const std::vector<AimSample>& aims,const std::vector<TrackSample>& s,const MapTiles::TileSet& tiles,bool rested){
    using namespace RecorderDetail;
    ThrowReport r;r.n=n;r.samples=s.size();
    if(s.empty()||aims.empty()){r.why="no samples";return r;}
    r.span=s.back().t-s.front().t;r.firstGap=s.front().t-aims.back().t;r.firstDistance=(s.front().p-aims.back().cam.location).Length();
    if(s.size()<6){r.why="too few samples (grenade seen late or briefly)";return r;}
    const std::size_t bounce=FirstBounce(s);
    r.bounced=bounce<s.size();
    const std::size_t flight=std::max<std::size_t>(bounce,3);
    if(r.bounced){r.contact=s[bounce-1].p;r.contactSpread=(s[bounce].p-s[bounce-1].p).Length();}
    else r.contact=s.back().p;
    r.rested=rested;r.rest=s.back().p;
    if(rested&&s.size()>=2){
        const double dt=s.back().t-s[s.size()-2].t;const double sp=dt>0?(s.back().p-s[s.size()-2].p).Length()/dt:0;
        if(sp>=BurstCmS&&!r.bounced){r.burst=true;r.burstSpeed=sp;r.burstAfter=s.back().t-s.front().t;}
    }
    // Release: the aim sample and mode whose flight best follows the samples before the bounce.
    std::size_t bestAim=0;double bestOver=1e30,bestUnder=1e30;std::size_t aimOver=0,aimUnder=0;
    const std::size_t stride=std::max<std::size_t>(1,aims.size()/120);
    for(std::size_t ai=0;ai<aims.size();ai+=stride){
        const auto& a=aims[ai];if(a.t>=s.front().t)continue;
        for(ThrowMode m:{ThrowMode::Overhand,ThrowMode::Underhand}){
            const auto path=FlightPath(a.cam,ParamsFor(m,a.cam.rotation.x,a.ownerVelocity),s[flight-1].t-a.t+Window+.05);
            double sum=0;for(std::size_t i=0;i<flight;i++){const double d=PathDistance(path,a.t,Detail::SubStep,s[i].p,s[i].t,Window);sum+=d*d;}
            const double rms=std::sqrt(sum/double(flight));
            if(m==ThrowMode::Overhand&&rms<bestOver){bestOver=rms;aimOver=ai;}
            if(m==ThrowMode::Underhand&&rms<bestUnder){bestUnder=rms;aimUnder=ai;}
        }
    }
    if(bestOver>=1e30&&bestUnder>=1e30){r.why="no aim sample before the first sighting";return r;}
    r.rmsOver=bestOver;r.rmsUnder=bestUnder;r.mode=bestUnder<bestOver?ThrowMode::Underhand:ThrowMode::Overhand;
    bestAim=r.mode==ThrowMode::Underhand?aimUnder:aimOver;
    const auto& a=aims[bestAim];r.releaseLag=s.front().t-a.t;
    // What the overlay drew (always overhand), and the fitted mode's arc.
    r.drawn=ComputeArc(a.cam,ParamsFor(ThrowMode::Overhand,a.cam.rotation.x,a.ownerVelocity),tiles,a.groundZ,-1);
    r.fitted=r.mode==ThrowMode::Underhand?ComputeArc(a.cam,ParamsFor(ThrowMode::Underhand,a.cam.rotation.x,a.ownerVelocity),tiles,a.groundZ,-1):r.drawn;
    auto miss=[&](const Arc& arc,double& h,double& z){h=std::hypot(arc.end.x-r.contact.x,arc.end.y-r.contact.y);z=arc.end.z-r.contact.z;};
    miss(r.drawn,r.missH,r.missZ);miss(r.fitted,r.missFittedH,r.missFittedZ);
    if(r.burst&&!r.bounced){
        const auto path=FlightPath(a.cam,ParamsFor(r.mode,a.cam.rotation.x,a.ownerVelocity),s.back().t-a.t+Window+.05);
        r.burstOffPath=PathDistance(path,a.t,Detail::SubStep,s.back().p,s.back().t,Window);
    }
    // Launch: the fitted real flight where it passes closest to the predicted start point.
    const auto q=Quadratic::Fit(s,0,flight);
    if(q.ok){
        const auto prm=ParamsFor(r.mode,a.cam.rotation.x,a.ownerVelocity);Vector o,v0;Launch(a.cam,prm,o,v0);
        double bestT=s.front().t,bestD=1e30;
        for(double t=a.t-.2;t<=s.front().t;t+=.002){const double d=(q.At(t)-o).Length();if(d<bestD){bestD=d;bestT=t;}}
        const Vector v=q.Velocity(bestT);
        r.startOff=bestD;r.extrapolated=s.front().t-bestT;
        r.speed=v.Length();r.speedPredicted=v0.Length();
        r.pitch=std::atan2(v.z,std::hypot(v.x,v.y))/Detail::Rad;r.pitchPredicted=std::atan2(v0.z,std::hypot(v0.x,v0.y))/Detail::Rad;
        r.flightSpan=s[flight-1].t-s.front().t;r.gravity=-2*q.c.z;
        const Vector mid=q.Velocity((s.front().t+s[flight-1].t)/2);const double h2=mid.x*mid.x+mid.y*mid.y;
        r.damping=h2>0?-(2*q.c.x*mid.x+2*q.c.y*mid.y)/h2:0;
    }
    r.analysed=true;return r;
}

// Follows your throws: Aim() each frame the arc shows, Observe() each frame
// with the frame's grenades. A grenade counts as yours when it first shows
// up within 1.5 s of the last aim and no further from that camera than a
// throw could carry it. It is followed until it rests 1 s, disappears
// (explodes) for 0.5 s, or 12 s pass.
class ThrowRecorder{
public:
    static constexpr double AimKeep=1.5,MaxCmS=3000,NearCm=300,StillSeconds=1,GoneSeconds=.5,MaxSeconds=12,StillCm=2;
    void Aim(double t,const Camera& cam,Vector ownerVelocity,double groundZ){
        if(!aims_.empty()&&t<=aims_.back().t)return;
        aims_.push_back({t,cam,ownerVelocity,groundZ});
        std::size_t drop=0;while(drop<aims_.size()&&t-aims_[drop].t>AimKeep)++drop;
        aims_.erase(aims_.begin(),aims_.begin()+std::ptrdiff_t(drop));
    }
    std::vector<ThrowReport> Observe(double t,const std::vector<ActiveProjectile>& projectiles,const MapTiles::TileSet& tiles){
        std::vector<ThrowReport> done;
        for(const auto& g:projectiles){
            if(g.kind!=ProjectileKind::Grenade||!g.position.Valid())continue;
            auto it=tracks_.find(g.actor);
            if(it==tracks_.end()){
                if(!seen_.emplace(g.actor,t).second||aims_.empty())continue;
                const auto& last=aims_.back();const double gap=t-last.t;
                if(gap<0||gap>AimKeep||(g.position-last.cam.location).Length()>NearCm+MaxCmS*gap)continue;
                Track tr;tr.aims=aims_;tr.started=t;tr.lastMove=tr.lastSeen=t;tr.samples.push_back({t,g.position});
                tracks_.emplace(g.actor,std::move(tr));continue;
            }
            auto& tr=it->second;tr.lastSeen=t;
            if((g.position-tr.samples.back().p).Length()>=StillCm){tr.samples.push_back({t,g.position});tr.lastMove=t;}
        }
        for(auto it=tracks_.begin();it!=tracks_.end();){
            const auto& tr=it->second;
            const bool still=t-tr.lastMove>=StillSeconds,gone=t-tr.lastSeen>=GoneSeconds,old=t-tr.started>=MaxSeconds;
            if(still||gone||old){done.push_back(AnalyzeThrow(++count_,tr.aims,tr.samples,tiles,still&&!gone));it=tracks_.erase(it);}
            else ++it;
        }
        for(auto it=seen_.begin();it!=seen_.end();){if(t-it->second>120)it=seen_.erase(it);else ++it;}
        return done;
    }
    int Count() const{return count_;}
    bool Busy() const{return !tracks_.empty();}
private:
    struct Track{std::vector<AimSample> aims;std::vector<TrackSample> samples;double started{},lastMove{},lastSeen{};};
    std::vector<AimSample> aims_;std::map<std::uint64_t,Track> tracks_;std::map<std::uint64_t,double> seen_;int count_=0;
};

// Height of the first solid surface under a point, scanning from 1 m above
// it down to 3 m below in 2 cm steps; false where no map data is loaded.
inline bool SurfaceBelow(const MapTiles::TileSet& tiles,Vector feet,double& z){
    using Hit=MapTiles::TileSet::Hit;
    bool open=false; // a surface counts only below open space (not inside a wall or ceiling)
    for(double h=feet.z+100;h>=feet.z-300;h-=2){
        const Hit hit=tiles.Probe({feet.x,feet.y,h});
        if(hit==Hit::Missing)return false;
        if(hit==Hit::None)open=true;
        else if(open){z=h+2;return true;} // the open step above
    }
    return false;
}
}
