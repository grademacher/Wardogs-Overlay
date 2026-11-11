#pragma once
#include <string>
#include <string_view>
namespace Wardogs {
enum class WeaponKind { Other, SMG, Pistol, Sniper, Marksman, Assault, LMG, Shotgun, Launcher, Count };
inline WeaponKind ClassifyWeapon(std::string_view model) {
    if(model=="A91")return WeaponKind::Assault;
    if(model=="AK47M")return WeaponKind::Assault;
    if(model=="Fal")return WeaponKind::Assault;
    if(model=="Galil")return WeaponKind::Assault;
    if(model=="KH2002")return WeaponKind::Assault;
    if(model=="M4")return WeaponKind::Assault;
    if(model=="TAR21")return WeaponKind::Assault;
    if(model=="WEPN_037")return WeaponKind::Assault;
    if(model=="RFB")return WeaponKind::Marksman;
    if(model=="SKS")return WeaponKind::Marksman;
    if(model=="SVDM")return WeaponKind::Marksman;
    if(model=="WEPN_034")return WeaponKind::Marksman;
    if(model=="LMG_02")return WeaponKind::LMG;
    if(model=="M249")return WeaponKind::LMG;
    if(model=="WEPN_036")return WeaponKind::LMG;
    if(model=="AT4")return WeaponKind::Launcher;
    if(model=="CGM4")return WeaponKind::Launcher;
    if(model=="Deagle")return WeaponKind::Pistol;
    if(model=="G60")return WeaponKind::Pistol;
    if(model=="Judge")return WeaponKind::Pistol;
    if(model=="M1911")return WeaponKind::Pistol;
    if(model=="MP5")return WeaponKind::SMG;
    if(model=="MP7")return WeaponKind::SMG;
    if(model=="SMG3")return WeaponKind::SMG;
    if(model=="Vector")return WeaponKind::SMG;
    if(model=="WEPN_031")return WeaponKind::SMG;
    if(model=="M12G")return WeaponKind::Shotgun;
    if(model=="MRAD")return WeaponKind::Sniper;
    if(model=="Mosin")return WeaponKind::Sniper;
    if(model=="SV98")return WeaponKind::Sniper;
    if(model=="WEPN_035")return WeaponKind::Sniper;
    return WeaponKind::Other;
}
inline std::string WeaponLabel(std::string_view tag) {
    constexpr std::string_view prefix="Item.Weapon.";
    if(!tag.starts_with(prefix)||tag.size()<=prefix.size()||tag.size()>128)return {};
    return std::string(tag.substr(prefix.size()));
}
// Do not equate purchase history with the currently carried inventory.
inline constexpr bool PlayerValueAvailable=false;
}
