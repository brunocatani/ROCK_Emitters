#include "runtime/WeaponEmitterPolicy.h"
#include <array>
#include <iostream>

int main() {
    using namespace rock_emitters::weapon_emitter;
    // Names/shader roles captured with nif_mcp from the installed RU556,
    // FAL, SREP and Glock19x assets; see the dated research report.
    struct Shape {const char* name; const char* material; bool effect; bool hide;};
    constexpr std::array ru556{
        Shape{"LaserSightBeam:0","",true,true},
        Shape{"LaserSightDot:0","",true,true},
        Shape{"LaserSight:0","Materials\\Weapons\\RU556\\Attachments\\LaserSight_PEQ15.BGSM",false,false}};
    constexpr std::array srep{
        Shape{"BeamMesh","",true,true},
        Shape{"BeamDot","",true,true},
        Shape{"Laser","Materials\\foc\\Weapons\\Universal\\UnivLaser\\univweaponlaser.BGSM",false,false}};
    bool ok=true;
    const auto verify=[&](const auto& capture,bool laser,bool light) {
        for(const auto& shape:capture)if((shape.effect && effectLeaf(shape.name,shape.material,laser,light))!=shape.hide){std::cerr<<"Incorrect suppression: "<<shape.name<<'\n';ok=false;}
    };
    verify(ru556,laserRole("LaserSightBone:0"),false);
    verify(srep,laserRole("WeaponLaser"),false);
    constexpr std::array fal{
        Shape{"LaserSightBeam:0","Materials\\Weapons\\Wanamingo\\FNFAL\\Underbarrel\\Laser_Red.BGSM",true,true},
        Shape{"LaserSightDot:0","Materials\\Weapons\\Wanamingo\\FNFAL\\Underbarrel\\LaserDot_Red.BGSM",true,true}};
    verify(fal,false,false);
    constexpr std::array glock{
        Shape{"Flashlight:0","Materials\\Weapons\\Glock19x\\Attachments\\Flashlight_TLR7.BGSM",false,false},
        Shape{"Lense:0","Materials\\Weapons\\Glock19x\\Attachments\\Effects\\Glass.BGSM.BGEM",true,false}};
    verify(glock,false,lightRole("Flashlight"));
    // An optic alongside a combined module must retain its independently
    // corrected reticle. Evidence propagates only inside the module subtree.
    if(effectLeaf("Reticle:0","",true,true))ok=false;
    return ok?0:1;
}
