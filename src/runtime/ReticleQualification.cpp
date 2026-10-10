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
            if (contains(s,"retic")||contains(s,"retuc")||contains(s,"crosshair")||contains(s,"red_dot")||contains(s,"reddot")) return Role::Reticle;
            if (contains(s,"fade")||contains(s,"parallax")) return Role::Other;
            if (contains(s,"glass")||contains(s,"lens")) return Role::Lens;
            return Role::Other;
        }
        // Infinite line parallel to the viewing axis. Front-facing native
        // triangles alone obstruct a one-sided housing; no invented backfaces.
        bool intersects(const Mesh& m, Vec3 p, Vec3 direction)
        {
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
                if (u>=-1e-5f && v>=-1e-5f && u+v<=1.00001f) return true;
            }
            return false;
        }
    }

    Role role(std::string_view node, std::string_view material, std::string_view texture) noexcept
    {
        material=material.substr(material.find_last_of("/\\")+1);
        texture=texture.substr(texture.find_last_of("/\\")+1);
        const auto a=hint(node), b=hint(material);
        if (a!=Role::Other && b!=Role::Other && a!=b) return Role::Other;
        if (a!=Role::Other) return a;
        if (b!=Role::Other) return b;
        return hint(texture);
    }

    bool opticalGlowDot(std::string_view node, std::string_view texture,
        bool angularFalloff, bool lensSibling) noexcept
    {
        texture=texture.substr(texture.find_last_of("/\\")+1);
        return angularFalloff && lensSibling && contains(node,"tritiumdot") && contains(texture,"glowspot");
    }

    const char* name(Result r) noexcept
    {
        switch(r) {
        case Result::Ready:return "ready";
        case Result::InvalidMesh:return "invalid-or-large-mesh";
        case Result::ReticleMapping:return "unsupported-reticle-mapping";
        case Result::Alignment:return "unaligned-optical-surfaces";
        case Result::Closed:return "closed-or-obstructed-channel";
        }
        return "unknown";
    }
    Result qualify(std::span<const Mesh> meshes, Frame& out, Vec3 viewForward) noexcept
    {
        out={};
        if (meshes.size()<2 || meshes.size()>maximumMeshes) return Result::InvalidMesh;
        std::size_t triangles=0;
        for (const auto& m:meshes) {
            if (m.vertices.size()<3 || m.vertices.size()>maximumVertices || m.indices.empty() || m.indices.size()%3) return Result::InvalidMesh;
            triangles+=m.indices.size()/3;
            if (triangles>maximumTriangles) return Result::InvalidMesh;
            for (const auto& v:m.vertices) if (!finite(v.position)||!std::isfinite(v.u)||!std::isfinite(v.v)) return Result::InvalidMesh;
            for (auto i:m.indices) if (i>=m.vertices.size()) return Result::InvalidMesh;
        }
        const auto& reticle=meshes[0];
        // Fit the UV frame across the whole mesh. Tiny fan triangles amplify
        // half-float quantization (the Compact Point reticle is a real example).
        double mu=0,mv=0;std::array<double,3> mean{};
        for (const auto& v:reticle.vertices) {mu+=v.u;mv+=v.v;mean[0]+=v.position.x;mean[1]+=v.position.y;mean[2]+=v.position.z;}
        const double count=double(reticle.vertices.size());mu/=count;mv/=count;
        for (auto& x:mean) x/=count;
        double uu=0,uv=0,vv=0;std::array<double,3> pu{},pv{};
        for (const auto& v:reticle.vertices) {
            const double u=v.u-mu,t=v.v-mv;uu+=u*u;uv+=u*t;vv+=t*t;
            const std::array<double,3> delta{v.position.x-mean[0],v.position.y-mean[1],v.position.z-mean[2]};
            for (std::size_t i=0;i<3;++i) {pu[i]+=delta[i]*u;pv[i]+=delta[i]*t;}
        }
        const double determinant=uu*vv-uv*uv;
        if (!std::isfinite(determinant) || determinant<=1e-12) return Result::ReticleMapping;
        std::array<float,3> us{},vs{},os{};
        for (std::size_t i=0;i<3;++i) {
            const double u=(pu[i]*vv-pv[i]*uv)/determinant,v=(pv[i]*uu-pu[i]*uv)/determinant;
            us[i]=float(u);vs[i]=float(v);os[i]=float(mean[i]-u*mu-v*mv);
        }
        const Vec3 du{us[0],us[1],us[2]},dv{vs[0],vs[1],vs[2]},origin{os[0],os[1],os[2]};
        const float width=length(du),height=length(dv);
        if (width<1e-4f || height<1e-4f || !std::isfinite(width+height) ||
            std::abs(dot(du,dv))>width*height*0.01f) return Result::ReticleMapping;
        float minU=INFINITY,maxU=-INFINITY,minV=INFINITY,maxV=-INFINITY;
        for (const auto& v:reticle.vertices) {
            if (length(sub(v.position,add(origin,add(mul(du,v.u),mul(dv,v.v)))))>std::max(width,height)*0.03f) return Result::ReticleMapping;
            minU=std::min(minU,v.u); maxU=std::max(maxU,v.u); minV=std::min(minV,v.v);maxV=std::max(maxV,v.v);
        }
        if (maxU-minU<1e-5f || maxV-minV<1e-5f) return Result::ReticleMapping;
        out.uvBounds={minU,minV,maxU-minU,maxV-minV};
        out.reticleCenter=add(origin,add(mul(du,(minU+maxU)*.5f),mul(dv,(minV+maxV)*.5f)));
        out.right=mul(du,1/width);
        auto normal=cross(du,dv);normal=mul(normal,1/length(normal));
        if (!finite(viewForward) || std::abs(dot(normal,viewForward))<1e-5f) return Result::Alignment;
        out.aspect=(width*(maxU-minU))/(height*(maxV-minV));
        if (dot(normal,viewForward)<0) {
            normal=mul(normal,-1);
            out.uvBounds[1]+=out.uvBounds[3];out.uvBounds[3]=-out.uvBounds[3];
        }
        out.forward=normal;
        // The reticle UV frame gives the viewing direction even for curved,
        // multiple or coplanar lens surfaces. Choose the rear surface on-axis.
        float rear=INFINITY;
        for (std::size_t i=1;i<meshes.size();++i) {
            const auto& lens=meshes[i];
            if (!lens.lens || !intersects(lens,out.reticleCenter,normal)) continue;
            float minimum=INFINITY,maximum=-INFINITY;
            for (const auto& v:lens.vertices) {
                const float axial=dot(sub(v.position,out.reticleCenter),normal);
                minimum=std::min(minimum,axial);maximum=std::max(maximum,axial);
            }
            const float axial=(minimum+maximum)*.5f;
            if (axial<rear) { rear=axial;out.lensMesh=i; }
        }
        // Some open holographic sights have housing and a reticle card but
        // no glass mesh. The authored card supplies bounded coverage; the
        // housing still rejects a closed channel and clips pixels by depth.
        if (!out.lensMesh) rear=0;
        out.lensCenter=add(out.reticleCenter,mul(normal,rear));
        for (std::size_t i=1;i<meshes.size();++i)
            if (!meshes[i].lens && meshes[i].occluder && intersects(meshes[i],out.lensCenter,normal)) return Result::Closed;
        // Put the projected symbol beyond the whole optic. Native depth then
        // clips the far end of a tube even if the authored reticle is at its rear.
        float far=0;
        for (const auto& m:meshes) for (const auto& v:m.vertices)
            far=std::max(far,dot(sub(v.position,out.reticleCenter),normal));
        out.reticleCenter=add(out.reticleCenter,mul(normal,far));
        return Result::Ready;
    }
}
