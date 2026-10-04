#include "runtime/ReticleQualification.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace rock_emitters::reticle_qualification
{
    namespace
    {
        Vec3 add(Vec3 a, Vec3 b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
        Vec3 sub(Vec3 a, Vec3 b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
        Vec3 mul(Vec3 a, float f) { return {a.x*f,a.y*f,a.z*f}; }
        float dot(Vec3 a, Vec3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
        Vec3 cross(Vec3 a, Vec3 b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
        float length(Vec3 a) { return std::sqrt(dot(a,a)); }
        bool finite(Vec3 a) { return std::isfinite(a.x)&&std::isfinite(a.y)&&std::isfinite(a.z); }
        char lower(char c) { return c>='A'&&c<='Z' ? char(c+'a'-'A') : c; }
        bool contains(std::string_view s, std::string_view token)
        {
            if (s.size()>1024 || s.size()<token.size()) return false;
            for (std::size_t i=0;i<=s.size()-token.size();++i) {
                bool match=true;
                for (std::size_t j=0;j<token.size();++j) match=match && lower(s[i+j])==token[j];
                if (match) return true;
            }
            return false;
        }
        Role hint(std::string_view s)
        {
            if (contains(s,"reticle")||contains(s,"reticule")||contains(s,"crosshair")) return Role::Reticle;
            if (contains(s,"glass")||contains(s,"lens")) return Role::Lens;
            return Role::Other;
        }
        // Infinite line parallel to the viewing axis. Front-facing native
        // triangles alone obstruct a one-sided housing; no invented backfaces.
        bool intersects(const Mesh& m, Vec3 p, Vec3 direction, Frame* capture=nullptr)
        {
            bool hit=false;
            for (std::size_t i=0;i<m.indices.size();i+=3) {
                const auto a=m.vertices[m.indices[i]].position;
                const auto b=sub(m.vertices[m.indices[i+1]].position,a);
                const auto c=sub(m.vertices[m.indices[i+2]].position,a);
                const auto h=cross(direction,c);
                const float d=dot(b,h);
                if (std::abs(d)<1e-7f || (!m.twoSided && d<0)) continue;
                const auto q=sub(p,a);
                const float u=dot(q,h)/d;
                const float v=dot(direction,cross(q,b))/d;
                if (u>=-1e-5f && v>=-1e-5f && u+v<=1.00001f) {
                    if (!capture) return true;
                    if (capture->lensSamples==capture->lensUv.size()) return false;
                    const auto& v0=m.vertices[m.indices[i]];
                    const auto& v1=m.vertices[m.indices[i+1]];
                    const auto& v2=m.vertices[m.indices[i+2]];
                    const float tu=v0.u+(v1.u-v0.u)*u+(v2.u-v0.u)*v;
                    const float tv=v0.v+(v1.v-v0.v)*u+(v2.v-v0.v)*v;
                    if (tu<0 || tu>1 || tv<0 || tv>1) return false;
                    capture->lensUv[capture->lensSamples++]={tu,tv};
                    hit=true;
                }
            }
            return hit;
        }
    }

    Role role(std::string_view node, std::string_view material) noexcept
    {
        // Directory names such as "lenses" are not evidence for a mesh role.
        material=material.substr(material.find_last_of("/\\")+1);
        const auto a=hint(node), b=hint(material);
        if (a!=Role::Other && b!=Role::Other && a!=b) return Role::Other;
        return a!=Role::Other ? a : b;
    }
    const char* name(Result r) noexcept
    {
        switch(r) {
        case Result::Ready:return "ready";
        case Result::InvalidMesh:return "invalid-or-large-mesh";
        case Result::ReticleMapping:return "unsupported-reticle-mapping";
        case Result::LensShape:return "unsupported-lens-shape";
        case Result::Alignment:return "unaligned-optical-surfaces";
        case Result::Closed:return "closed-or-obstructed-channel";
        }
        return "unknown";
    }
    Result qualify(std::span<const Mesh> meshes, Frame& out) noexcept
    {
        out={};
        if (meshes.size()<3 || meshes.size()>maximumMeshes) return Result::InvalidMesh;
        std::size_t triangles=0;
        for (const auto& m:meshes) {
            if (m.vertices.size()<3 || m.vertices.size()>maximumVertices || m.indices.empty() || m.indices.size()%3) return Result::InvalidMesh;
            triangles+=m.indices.size()/3;
            if (triangles>maximumTriangles) return Result::InvalidMesh;
            for (const auto& v:m.vertices) if (!finite(v.position)||!std::isfinite(v.u)||!std::isfinite(v.v)) return Result::InvalidMesh;
            for (auto i:m.indices) if (i>=m.vertices.size()) return Result::InvalidMesh;
        }
        const auto& reticle=meshes[0];
        Vec3 du{},dv{},origin{};
        bool mapped=false;
        for (std::size_t i=0;i<reticle.indices.size();i+=3) {
            const auto& a=reticle.vertices[reticle.indices[i]];
            const auto& b=reticle.vertices[reticle.indices[i+1]];
            const auto& c=reticle.vertices[reticle.indices[i+2]];
            const float bu=b.u-a.u,bv=b.v-a.v,cu=c.u-a.u,cv=c.v-a.v;
            const float d=bu*cv-bv*cu;
            if (std::abs(d)<1e-6f) continue;
            du=mul(sub(mul(sub(b.position,a.position),cv),mul(sub(c.position,a.position),bv)),1/d);
            dv=mul(sub(mul(sub(c.position,a.position),bu),mul(sub(b.position,a.position),cu)),1/d);
            origin=sub(sub(a.position,mul(du,a.u)),mul(dv,a.v));
            mapped=true;break;
        }
        const float width=length(du),height=length(dv);
        if (!mapped || width<1e-4f || height<1e-4f || !std::isfinite(width+height) ||
            width/height<0.25f || width/height>4 || std::abs(dot(du,dv))>width*height*0.01f) return Result::ReticleMapping;
        float minU=1,maxU=0,minV=1,maxV=0;
        for (const auto& v:reticle.vertices) {
            if (length(sub(v.position,add(origin,add(mul(du,v.u),mul(dv,v.v)))))>std::max(width,height)*0.012f ||
                v.u<-.002f || v.v<-.002f || v.u>1.002f || v.v>1.002f) return Result::ReticleMapping;
            minU=std::min(minU,v.u); maxU=std::max(maxU,v.u); minV=std::min(minV,v.v);maxV=std::max(maxV,v.v);
        }
        if (minU>.002f || minV>.002f || maxU<.998f || maxV<.998f) return Result::ReticleMapping;
        out.reticleCenter=add(origin,mul(add(du,dv),.5f));
        out.right=mul(du,1/width);
        auto normal=cross(du,dv);normal=mul(normal,1/length(normal));
        Vec3 minimum{INFINITY,INFINITY,INFINITY},maximum{-INFINITY,-INFINITY,-INFINITY};
        const auto up=mul(dv,-1/height);
        for (const auto& v:meshes[1].vertices) {
            const auto delta=sub(v.position,out.reticleCenter);
            const Vec3 q{dot(delta,out.right),dot(delta,normal),dot(delta,up)};
            minimum={std::min(minimum.x,q.x),std::min(minimum.y,q.y),std::min(minimum.z,q.z)};
            maximum={std::max(maximum.x,q.x),std::max(maximum.y,q.y),std::max(maximum.z,q.z)};
        }
        const auto extent=sub(maximum,minimum),middle=mul(add(minimum,maximum),.5f);
        const float radius=std::min(extent.x,extent.z)*.5f;
        if (radius<.02f || radius>20 || extent.y>radius*2.0f) return Result::LensShape;
        if (std::abs(middle.y)<radius*.1f || std::abs(middle.y)>100*radius ||
            std::abs(middle.x)>radius*.15f || std::abs(middle.z)>radius*.15f) return Result::Alignment;
        out.forward=mul(normal,middle.y<0 ? 1.0f : -1.0f);
        // buildEyeAim uses cross(right, forward) for up. Reject mirrored UVs;
        // guessing their orientation would silently invert an authored symbol.
        if (dot(cross(out.right,out.forward),up)<.99f) return Result::ReticleMapping;
        out.lensCenter=add(out.reticleCenter,add(mul(out.right,middle.x),add(mul(normal,middle.y),mul(up,middle.z))));
        out.aspect=width/height;
        // Require a small clear central region, not merely a crack or a rear
        // transparent card covering a solid scope. Full native depth still
        // clips the corrected footprint against the whole scene every draw.
        constexpr std::array<std::array<float,2>,5> probes{{{0,0},{.15f,0},{-.15f,0},{0,.15f},{0,-.15f}}};
        for (const auto& q:probes) {
            const auto p=add(out.lensCenter,add(mul(out.right,q[0]*radius),mul(up,q[1]*radius)));
            if (!intersects(meshes[1],p,out.forward,&out)) return Result::LensShape;
            for (std::size_t i=2;i<meshes.size();++i) if (intersects(meshes[i],p,out.forward)) return Result::Closed;
        }
        return Result::Ready;
    }
}
