#include "renderer/ShaderLibrary.h"
#include "core/Logger.h"

#include <fstream>
#include <sstream>
#include <array>

namespace nfsmw {

namespace fs = std::filesystem;

// ─── Compact embedded fallbacks ───────────────────────────────────────────────
// These run only when the matching file under assets/shaders/ is missing. They
// are deliberately simpler than the shipped files (no scattering grade / bloom
// tuning) but are correct enough that the editor never black-screens.
namespace {

const char* kWorldVsFallback = R"GLSL(
#version 330 core
layout(location=0) in vec3 aPos;
layout(location=1) in vec3 aNormal;
layout(location=2) in vec2 aUV;
layout(location=3) in vec4 aColor;
uniform mat4 uModel; uniform mat3 uNormalMat; uniform mat4 uView; uniform mat4 uProj;
out vec3 vWorldPos; out vec3 vNormal; out vec2 vUV; out vec4 vColor;
void main(){ vec4 w=uModel*vec4(aPos,1.0); vWorldPos=w.xyz; vNormal=uNormalMat*aNormal;
             vUV=aUV; vColor=aColor; gl_Position=uProj*uView*w; }
)GLSL";

const char* kWorldFsFallback = R"GLSL(
#version 330 core
in vec3 vWorldPos; in vec3 vNormal; in vec2 vUV; in vec4 vColor;
out vec4 FragColor;
uniform sampler2D uTex; uniform bool uHasTex; uniform int uBlendMode;
uniform bool uSelected; uniform bool uDebugUntex;
uniform vec3 uLightDir; uniform vec3 uLightColor; uniform vec3 uAmbient;
uniform vec3 uCamPos; uniform vec3 uFogColor; uniform float uFogDensity;
uniform vec3 uScatterColor; uniform float uScatterStrength; uniform float uMinLight;
void main(){
    if(uDebugUntex && !uHasTex && uBlendMode!=2 && uBlendMode!=3){ FragColor=vec4(1.0,0.0,1.0,1.0); return; }
    float fog = uFogDensity>0.0 ? clamp(1.0-exp(-length(vWorldPos-uCamPos)*uFogDensity),0.0,0.94) : 0.0;
    if(uBlendMode==2){
        vec3 g = uHasTex ? texture(uTex,vUV).rgb*vColor.rgb*2.0 : vColor.rgb;
        FragColor=vec4(g,(uHasTex?1.0:vColor.a)*(1.0-fog)); return;
    }
    if(uBlendMode==3){
        vec3 deep=vec3(0.05,0.18,0.24);
        vec3 w = uHasTex ? mix(texture(uTex,vUV).rgb,deep,0.40) : deep+vColor.rgb*0.20;
        w += vec3(0.03,0.06,0.08); float a=0.60;
        if(fog>0.0){ w=mix(w,uFogColor,fog); a*=(1.0-0.5*fog); }
        if(uSelected) w=mix(w,vec3(1.0,0.6,0.1),0.35);
        FragColor=vec4(w,a); return;
    }
    vec3 baseRGB=vec3(1.0); float alpha=1.0;
    if(uHasTex){ vec4 t=texture(uTex,vUV); if(uBlendMode==0 && t.a<0.5) discard;
                 baseRGB=t.rgb; alpha=(uBlendMode==1)?1.0:t.a; }
    vec3 N=normalize(vNormal);
    vec3 radiosity=vColor.rgb*uAmbient*2.0;
    float ndl=max(dot(N,normalize(-uLightDir)),0.0);
    vec3 col=(radiosity+ndl*uLightColor)*baseRGB;
    vec3 albedo=uHasTex?baseRGB:vColor.rgb*2.0;
    col=max(col,albedo*uMinLight+vec3(0.02));
    if(uSelected) col=mix(col,vec3(1.0,0.6,0.1),0.35);
    if(fog>0.0) col=mix(col,uFogColor,fog);
    FragColor=vec4(col,alpha);
}
)GLSL";

const char* kSkyVsFallback = R"GLSL(
#version 330 core
out vec2 vNDC;
void main(){ vec2 p=vec2((gl_VertexID==1)?3.0:-1.0,(gl_VertexID==2)?3.0:-1.0);
             vNDC=p; gl_Position=vec4(p,0.99999,1.0); }
)GLSL";

const char* kSkyFsFallback = R"GLSL(
#version 330 core
in vec2 vNDC; uniform mat4 uInvVP; uniform vec3 uCamPos;
uniform vec3 uHorizon; uniform vec3 uZenith; uniform vec3 uLightDir; uniform vec3 uSunColor;
out vec4 FragColor;
void main(){
    vec4 far=uInvVP*vec4(vNDC,1.0,1.0); vec3 dir=normalize(far.xyz/far.w-uCamPos);
    float up=clamp(dir.z,-1.0,1.0);
    vec3 col = up>=0.0 ? mix(uHorizon,uZenith,pow(up,0.55))
                       : mix(uHorizon,uHorizon*0.82,clamp(-up*3.0,0.0,1.0));
    FragColor=vec4(col,1.0);
}
)GLSL";

const char* kGridVsFallback = R"GLSL(
#version 330 core
layout(location=0) in vec3 aPos;
uniform mat4 uView; uniform mat4 uProj; uniform vec3 uCamPos;
out vec3 vPos;
void main(){ vec3 p=aPos+vec3(uCamPos.xy,0.0); vPos=p; gl_Position=uProj*uView*vec4(p,1.0); }
)GLSL";

const char* kGridFsFallback = R"GLSL(
#version 330 core
in vec3 vPos; uniform vec3 uCamPos; uniform float uSpacing; uniform vec3 uLineColor;
out vec4 FragColor;
void main(){
    float dist=length(vPos.xy-uCamPos.xy);
    float range=max(abs(uCamPos.z),50.0)*20.0;
    float alpha=1.0-smoothstep(range*0.25,range,dist); if(alpha<=0.0) discard;
    vec2 g1=abs(fract(vPos.xy/uSpacing)-0.5);
    vec2 g2=abs(fract(vPos.xy/(uSpacing*10.0))-0.5);
    float l1=min(g1.x,g1.y), l2=min(g2.x,g2.y);
    float i1=1.0-smoothstep(0.0,fwidth(l1)*1.5,l1);
    float i2=1.0-smoothstep(0.0,fwidth(l2)*1.5,l2);
    float it=max(i1*0.35,i2*0.8); if(it<=0.01) discard;
    FragColor=vec4(vec3(0.5,0.5,0.58),it*alpha*0.7);
}
)GLSL";

const char* kWireVsFallback = R"GLSL(
#version 330 core
layout(location=0) in vec3 aPos;
uniform mat4 uModel; uniform mat4 uView; uniform mat4 uProj;
void main(){ gl_Position=uProj*uView*uModel*vec4(aPos,1.0); }
)GLSL";

const char* kWireFsFallback = R"GLSL(
#version 330 core
uniform vec4 uColor; out vec4 FragColor;
void main(){ FragColor=uColor; }
)GLSL";

const char* kFullscreenVsFallback = R"GLSL(
#version 330 core
out vec2 vUV;
void main(){ vec2 p=vec2((gl_VertexID==1)?3.0:-1.0,(gl_VertexID==2)?3.0:-1.0);
             vUV=(p+1.0)*0.5; gl_Position=vec4(p,0.0,1.0); }
)GLSL";

const char* kPrefilterFsFallback = R"GLSL(
#version 330 core
in vec2 vUV; uniform sampler2D uTex; uniform float uThreshold; uniform vec2 uTexel;
out vec4 FragColor;
void main(){ vec3 c=texture(uTex,vUV).rgb;
    float l=dot(c,vec3(0.2126,0.7152,0.0722));
    FragColor=vec4(c*max(l-uThreshold,0.0)/max(l,1e-4),1.0); }
)GLSL";

const char* kBlurFsFallback = R"GLSL(
#version 330 core
in vec2 vUV; uniform sampler2D uTex; uniform vec2 uDir; out vec4 FragColor;
void main(){ float w[5]=float[](0.227027,0.194595,0.121622,0.054054,0.016216);
    vec3 c=texture(uTex,vUV).rgb*w[0];
    for(int i=1;i<5;++i){ c+=texture(uTex,vUV+uDir*float(i)).rgb*w[i];
                          c+=texture(uTex,vUV-uDir*float(i)).rgb*w[i]; }
    FragColor=vec4(c,1.0); }
)GLSL";

const char* kCompositeFsFallback = R"GLSL(
#version 330 core
in vec2 vUV; uniform sampler2D uScene; uniform sampler2D uBloom;
uniform float uBloomStrength; uniform float uVignette; uniform float uExposure;
out vec4 FragColor;
void main(){ vec3 c=texture(uScene,vUV).rgb + texture(uBloom,vUV).rgb*uBloomStrength;
    c*=uExposure; vec2 d=vUV-0.5;
    c*=mix(1.0,smoothstep(0.85,0.32,length(d)),uVignette);
    FragColor=vec4(c,1.0); }
)GLSL";

struct BuiltinDef {
    const char* name;
    const char* vsFile;
    const char* fsFile;
    const char* vsFallback;
    const char* fsFallback;
};

const std::array<BuiltinDef, 7> kBuiltins = {{
    { "world",     "world.vert",      "world.frag",           kWorldVsFallback,      kWorldFsFallback     },
    { "sky",       "sky.vert",        "sky.frag",             kSkyVsFallback,        kSkyFsFallback       },
    { "grid",      "grid.vert",       "grid.frag",            kGridVsFallback,       kGridFsFallback      },
    { "wire",      "wire.vert",       "wire.frag",            kWireVsFallback,       kWireFsFallback      },
    { "prefilter", "fullscreen.vert", "post_prefilter.frag",  kFullscreenVsFallback, kPrefilterFsFallback },
    { "blur",      "fullscreen.vert", "post_blur.frag",       kFullscreenVsFallback, kBlurFsFallback      },
    { "composite", "fullscreen.vert", "post_composite.frag",  kFullscreenVsFallback, kCompositeFsFallback },
}};

/// Read a whole file to a string. Returns false if it cannot be opened.
bool ReadFile(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return !out.empty();
}

} // namespace

// ─── ShaderLibrary ────────────────────────────────────────────────────────────
bool ShaderLibrary::BuildProgram(const char* name, const char* vsFile, const char* fsFile,
                                 const char* vsFallback, const char* fsFallback) {
    std::string vs, fs;
    bool fromFile = false;
    if (!shaderDir_.empty()) {
        const bool haveVs = ReadFile(shaderDir_ / vsFile, vs);
        const bool haveFs = ReadFile(shaderDir_ / fsFile, fs);
        fromFile = haveVs && haveFs;
    }
    if (!fromFile) {
        vs = vsFallback;
        fs = fsFallback;
    }

    ShaderProgram prog;
    auto r = prog.Build(vs, fs);
    if (!r) {
        LOG_ERROR("ShaderLibrary: '{}' failed to compile ({}): {}",
                  name, fromFile ? "file" : "embedded", r.error);
        // If a file version failed, retry with the embedded fallback so a bad
        // user edit cannot take the whole editor down.
        if (fromFile) {
            ShaderProgram safe;
            if (auto r2 = safe.Build(vsFallback, fsFallback); r2) {
                programs_[name] = std::move(safe);
                LOG_WARN("ShaderLibrary: '{}' fell back to embedded source", name);
                return true;
            }
        }
        return false;
    }
    programs_[name] = std::move(prog);
    if (fromFile)
        LOG_DEBUG("ShaderLibrary: '{}' loaded from {}", name, (shaderDir_ / fsFile).string());
    return true;
}

Result<void> ShaderLibrary::Init(const fs::path& baseDir) {
    std::error_code ec;
    shaderDir_ = baseDir / "assets" / "shaders";
    if (!fs::exists(shaderDir_, ec)) {
        LOG_WARN("ShaderLibrary: {} not found; using embedded shaders",
                 shaderDir_.string());
        shaderDir_.clear();   // force embedded path
    }

    int ok = 0;
    for (const auto& b : kBuiltins)
        if (BuildProgram(b.name, b.vsFile, b.fsFile, b.vsFallback, b.fsFallback))
            ++ok;

    if (ok == 0)
        return Result<void>::Err("no shader programs compiled");
    if (ok < static_cast<int>(kBuiltins.size()))
        LOG_WARN("ShaderLibrary: only {}/{} programs compiled", ok, kBuiltins.size());
    LOG_INFO("ShaderLibrary: {} programs ready ({})",
             ok, shaderDir_.empty() ? "embedded" : shaderDir_.string());
    return Result<void>::Ok();
}

int ShaderLibrary::ReloadAll() {
    int ok = 0;
    for (const auto& b : kBuiltins)
        if (BuildProgram(b.name, b.vsFile, b.fsFile, b.vsFallback, b.fsFallback))
            ++ok;
    LOG_INFO("ShaderLibrary: reloaded {}/{} programs", ok, kBuiltins.size());
    return ok;
}

const ShaderProgram& ShaderLibrary::Get(std::string_view name) const {
    static const ShaderProgram kInvalid;
    auto it = programs_.find(std::string(name));
    return it != programs_.end() ? it->second : kInvalid;
}

Result<void> ShaderLibrary::ExportDefaults() const {
    if (shaderDir_.empty())
        return Result<void>::Err("no shader directory set");
    std::error_code ec;
    fs::create_directories(shaderDir_, ec);

    // Only write files that don't already exist so this can never clobber the
    // full-quality shaders shipped under assets/shaders/.
    auto write = [&](const char* file, const char* src) {
        const fs::path p = shaderDir_ / file;
        std::error_code fe;
        if (fs::exists(p, fe)) return;
        std::ofstream o(p, std::ios::binary);
        if (o) o << src;
    };
    for (const auto& b : kBuiltins) {
        write(b.vsFile, b.vsFallback);
        write(b.fsFile, b.fsFallback);
    }
    LOG_INFO("ShaderLibrary: exported default shaders to {}", shaderDir_.string());
    return Result<void>::Ok();
}

} // namespace nfsmw
