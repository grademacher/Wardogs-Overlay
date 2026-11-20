#pragma once
#include <string>
#include <string_view>
#include <algorithm>
#include <utility>
namespace Wardogs {
enum class WeaponKind { Other, SMG, Pistol, Sniper, Marksman, Assault, LMG, Shotgun, Launcher, Count };
// Sorted table + binary search instead of a 31-branch compare chain.
// Exact, case-sensitive model names only; prefixes must not match.
inline WeaponKind ClassifyWeapon(std::string_view model) {
    static constexpr std::pair<std::string_view,WeaponKind> table[]{
        {"A91",WeaponKind::Assault},{"AK47M",WeaponKind::Assault},{"AT4",WeaponKind::Launcher},{"CGM4",WeaponKind::Launcher},
        {"Deagle",WeaponKind::Pistol},{"Fal",WeaponKind::Assault},{"G60",WeaponKind::Pistol},{"Galil",WeaponKind::Assault},
        {"Judge",WeaponKind::Pistol},{"KH2002",WeaponKind::Assault},{"LMG_02",WeaponKind::LMG},{"M12G",WeaponKind::Shotgun},
        {"M1911",WeaponKind::Pistol},{"M249",WeaponKind::LMG},{"M4",WeaponKind::Assault},{"MP5",WeaponKind::SMG},
        {"MP7",WeaponKind::SMG},{"MRAD",WeaponKind::Sniper},{"Mosin",WeaponKind::Sniper},{"RFB",WeaponKind::Marksman},
        {"SKS",WeaponKind::Marksman},{"SMG3",WeaponKind::SMG},{"SV98",WeaponKind::Sniper},{"SVDM",WeaponKind::Marksman},
        {"TAR21",WeaponKind::Assault},{"Vector",WeaponKind::SMG},{"WEPN_031",WeaponKind::SMG},{"WEPN_034",WeaponKind::Marksman},
        {"WEPN_035",WeaponKind::Sniper},{"WEPN_036",WeaponKind::LMG},{"WEPN_037",WeaponKind::Assault}
    };
    static_assert(std::is_sorted(std::begin(table),std::end(table),
        [](const auto& a,const auto& b){return a.first<b.first;}),"weapon table must stay sorted");
    const auto it=std::lower_bound(std::begin(table),std::end(table),model,
        [](const auto& entry,std::string_view name){return entry.first<name;});
    return it!=std::end(table)&&it->first==model?it->second:WeaponKind::Other;
}
inline std::string WeaponLabel(std::string_view tag) {
    // Tag namespaces seen live: "Item.Weapon.M4" (SDK 516586) and
    // "Id.Item.Fists" (firing range, 2026-11-19 — the current build's item
    // namespace is Id.Item.*). Accept the weapon-specific prefixes first, then
    // any Id.Item.* entry as a generic label (fists, gadgets — still
    // informative); anything else returns empty and the class fallback runs.
    for(std::string_view prefix:{"Item.Weapon.","Id.Item.Weapon.","Id.Weapon."}) {
        if(tag.starts_with(prefix)&&tag.size()>prefix.size()&&tag.size()<=128)
            return std::string(tag.substr(prefix.size()));
    }
    constexpr std::string_view generic="Id.Item.";
    if(tag.starts_with(generic)&&tag.size()>generic.size()&&tag.size()<=128)
        return std::string(tag.substr(generic.size()));
    return {};
}
// Class-name fallback for when the ItemId gameplay tag is unreadable or not a
// weapon tag: strip engine class decorations ("WDPWeaponM4_C" -> "M4",
// "WEPN_031_C" -> "WEPN_031") so ClassifyWeapon still applies. Returns empty
// when nothing weapon-like remains.
inline std::string WeaponClassLabel(std::string_view klass) {
    if(klass.size()<3||klass.size()>128)return {};
    if(klass.ends_with("_C"))klass.remove_suffix(2);
    for(std::string_view prefix:{"WDPWeapon","WDWeapon","BHWeapon","WDP","Weapon"})
        if(klass.starts_with(prefix)){klass.remove_prefix(prefix.size());break;}
    if(klass.empty())return {};
    return std::string(klass);
}
// Do not equate purchase history with the currently carried inventory.
inline constexpr bool PlayerValueAvailable=false;
}
