#pragma once
#include "hybridworld_types.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <vector>

namespace hybridworld {
struct HybridWorldTerrainChunk {
    int32_t chunk_x=0, chunk_y=0;
    uint32_t samples_per_side=0;
    double chunk_world_size=0.0, sample_spacing=0.0;
    uint64_t version=0;
    std::vector<float> elevations;
};
class HybridWorldTerrainRuntime {
public:
    using ChunkMap = std::map<std::pair<int32_t,int32_t>,HybridWorldTerrainChunk>;
    const ChunkMap& chunks() const { return mChunks; }
    struct GroundSample { float height=0.f; HWVec3 normal{0.f,0.f,1.f}; uint64_t version=0; };
    bool replaceSnapshot(const std::vector<HybridWorldTerrainChunk>& chunks) {
        std::map<Key,HybridWorldTerrainChunk> candidate;
        double size=0.0, spacing=0.0;
        for (const auto& c:chunks) {
            if (!valid(c) || (size>0.0 && (!near(size,c.chunk_world_size)||!near(spacing,c.sample_spacing)))) return false;
            if (size==0.0) { size=c.chunk_world_size; spacing=c.sample_spacing; }
            if (!candidate.emplace(Key{c.chunk_x,c.chunk_y},c).second) return false;
        }
        if (!allSharedEdgesMatch(candidate)) return false;
        mChunks.swap(candidate); mChunkWorldSize=size; mSampleSpacing=spacing; return true;
    }
    bool upsertChunk(const HybridWorldTerrainChunk& c) {
        if (!valid(c) || (!mChunks.empty() && (!near(mChunkWorldSize,c.chunk_world_size)||!near(mSampleSpacing,c.sample_spacing)))) return false;
        const Key key{c.chunk_x,c.chunk_y}; auto it=mChunks.find(key);
        if (it!=mChunks.end() && c.version<=it->second.version) return false;
        if (!sharedEdgesMatch(c, key)) return false;
        mChunks[key]=c; mChunkWorldSize=c.chunk_world_size; mSampleSpacing=c.sample_spacing; return true;
    }
    bool sample(float x,float y,GroundSample& out) const {
        if (mChunks.empty()||!std::isfinite(x)||!std::isfinite(y)) return false;
        const double gx=static_cast<double>(x)/mChunkWorldSize, gy=static_cast<double>(y)/mChunkWorldSize;
        if (!std::isfinite(gx)||!std::isfinite(gy)||
            gx<static_cast<double>(std::numeric_limits<int32_t>::min())||
            gx>static_cast<double>(std::numeric_limits<int32_t>::max())||
            gy<static_cast<double>(std::numeric_limits<int32_t>::min())||
            gy>static_cast<double>(std::numeric_limits<int32_t>::max())) return false;
        // Chunk boundaries belong to the chunk on their positive side (floor convention).
        const int64_t cx=static_cast<int64_t>(std::floor(gx)), cy=static_cast<int64_t>(std::floor(gy));
        const double lx=static_cast<double>(x)-cx*mChunkWorldSize, ly=static_cast<double>(y)-cy*mChunkWorldSize;
        auto it=mChunks.find(Key{static_cast<int32_t>(cx),static_cast<int32_t>(cy)});
        if (it==mChunks.end()) return false;
        const auto& c=it->second; const uint32_t n=c.samples_per_side;
        const double fx=lx/c.sample_spacing, fy=ly/c.sample_spacing;
        const uint32_t x0=std::min(static_cast<uint32_t>(std::max(0.0,std::floor(fx))),n-2);
        const uint32_t y0=std::min(static_cast<uint32_t>(std::max(0.0,std::floor(fy))),n-2);
        const float tx=static_cast<float>(std::clamp(fx-x0,0.0,1.0)), ty=static_cast<float>(std::clamp(fy-y0,0.0,1.0));
        const auto at=[&c,n](uint32_t ix,uint32_t iy){return c.elevations[static_cast<size_t>(iy)*n+ix];};
        const float h00=at(x0,y0),h10=at(x0+1,y0),h01=at(x0,y0+1),h11=at(x0+1,y0+1);
        const float a=h00*(1.f-tx)+h10*tx,b=h01*(1.f-tx)+h11*tx;
        const float h=a*(1.f-ty)+b*ty;
        const float dx=((h10-h00)*(1.f-ty)+(h11-h01)*ty)/static_cast<float>(c.sample_spacing);
        const float dy=((h01-h00)*(1.f-tx)+(h11-h10)*tx)/static_cast<float>(c.sample_spacing);
        HWVec3 normal{-dx,-dy,1.f}; const float len=normal.length();
        if (!std::isfinite(h)||!std::isfinite(len)||len<=1e-6f) return false;
        out.height=h; out.normal=normal*(1.f/len); out.version=c.version; return true;
    }
    void clear(){mChunks.clear();mChunkWorldSize=0.0;mSampleSpacing=0.0;}
    size_t chunkCount() const{return mChunks.size();}
private:
    using Key=std::pair<int32_t,int32_t>;
    static bool near(double a,double b){return std::abs(a-b)<=std::max(1.0,std::abs(a))*1e-6;}
    static bool sameHeight(float a,float b) {
        return std::isfinite(a)&&std::isfinite(b)&&std::abs(a-b)<=1e-3f;
    }
    static bool sharedEdgeMatches(const HybridWorldTerrainChunk& a,
                                  const HybridWorldTerrainChunk& b,
                                  bool x_axis) {
        const uint32_t n=a.samples_per_side;
        if (x_axis) {
            for (uint32_t i=0;i<n;++i)
                if (!sameHeight(a.elevations[static_cast<size_t>(i)*n+(n-1)],
                                b.elevations[static_cast<size_t>(i)*n])) return false;
        } else {
            for (uint32_t i=0;i<n;++i)
                if (!sameHeight(a.elevations[static_cast<size_t>(n-1)*n+i],
                                b.elevations[i])) return false;
        }
        return true;
    }
    bool sharedEdgesMatch(const HybridWorldTerrainChunk& c,const Key& key) const {
        const auto check=[&](int64_t x,int64_t y,bool c_is_first,bool x_axis) {
            if (x<std::numeric_limits<int32_t>::min()||x>std::numeric_limits<int32_t>::max()||
                y<std::numeric_limits<int32_t>::min()||y>std::numeric_limits<int32_t>::max()) return true;
            const auto it=mChunks.find(Key{static_cast<int32_t>(x),static_cast<int32_t>(y)});
            if (it==mChunks.end()||it->first==key) return true;
            return c_is_first ? sharedEdgeMatches(c,it->second,x_axis)
                              : sharedEdgeMatches(it->second,c,x_axis);
        };
        return check(static_cast<int64_t>(c.chunk_x)+1,c.chunk_y,true,true) &&
               check(static_cast<int64_t>(c.chunk_x)-1,c.chunk_y,false,true) &&
               check(c.chunk_x,static_cast<int64_t>(c.chunk_y)+1,true,false) &&
               check(c.chunk_x,static_cast<int64_t>(c.chunk_y)-1,false,false);
    }
    static bool allSharedEdgesMatch(const std::map<Key,HybridWorldTerrainChunk>& chunks) {
        for (const auto& entry:chunks) {
            const auto& c=entry.second;
            if (c.chunk_x!=std::numeric_limits<int32_t>::max()) {
                const auto right=chunks.find(Key{static_cast<int32_t>(c.chunk_x+1),c.chunk_y});
                if (right!=chunks.end()&&!sharedEdgeMatches(c,right->second,true)) return false;
            }
            if (c.chunk_y!=std::numeric_limits<int32_t>::max()) {
                const auto upper=chunks.find(Key{c.chunk_x,static_cast<int32_t>(c.chunk_y+1)});
                if (upper!=chunks.end()&&!sharedEdgeMatches(c,upper->second,false)) return false;
            }
        }
        return true;
    }
    static bool valid(const HybridWorldTerrainChunk& c) {
        if(c.samples_per_side<2||c.samples_per_side>129||!std::isfinite(c.chunk_world_size)||
           c.chunk_world_size<=0.0||c.chunk_world_size>=1000000.0||!std::isfinite(c.sample_spacing)||
           c.sample_spacing<=0.0||c.version==0) return false;
        if(!near((c.samples_per_side-1)*c.sample_spacing,c.chunk_world_size)||
           c.elevations.size()!=static_cast<size_t>(c.samples_per_side)*c.samples_per_side) return false;
        for(float v:c.elevations) if(!std::isfinite(v)) return false;
        return true;
    }
    ChunkMap mChunks;
    double mChunkWorldSize=0.0,mSampleSpacing=0.0;
};
} // namespace hybridworld
