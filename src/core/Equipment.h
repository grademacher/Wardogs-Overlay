#pragma once
#include <string>
#include <string_view>
#include <algorithm>
#include <array>
#include <iterator>
namespace Wardogs {
enum class WeaponKind { Other, SMG, Pistol, Sniper, Marksman, Assault, LMG, Shotgun, Launcher, Count };
// What a player holds, from the held item's ItemId gameplay tag. known=false
// means the tag is in no table or family rule: label is then the tag itself
// (prefix stripped), shown raw so new items get noticed and added.
struct HeldItem { std::string label; WeaponKind kind=WeaponKind::Other; bool known=false; };
namespace Detail {
struct ItemEntry { std::string_view tag,label; WeaponKind kind; };
// Every held item probed live on 2026-12-12 (one firing-range probe per item). Sorted by
// tag (byte order); exact, case-sensitive matches only.
inline constexpr std::array<ItemEntry,52> items{{
    {"A91","A-91",WeaponKind::Assault},{"AK74M","AK-74",WeaponKind::Assault},{"ATMine","AT mine",WeaponKind::Other},
    {"Bandage","Health",WeaponKind::Other},{"Binoculars","Recon",WeaponKind::Other},
    {"C4Trigger","C4",WeaponKind::Other},{"CGM4","MAAWS",WeaponKind::Launcher},{"Claymore","Claymore",WeaponKind::Other},
    {"CombatBow","Bow",WeaponKind::Sniper},{"Crowbar","Halligan",WeaponKind::Other},
    {"Fists","Fists",WeaponKind::Other},{"FuelCan","Fuel can",WeaponKind::Other},
    {"Glock17","GGX 17",WeaponKind::Pistol},{"Judge","Judge",WeaponKind::Pistol},{"KH2002","KH-2002",WeaponKind::Assault},
    {"LMG_02","PKM",WeaponKind::LMG},{"Launcher_04","Verba",WeaponKind::Launcher},
    {"M249","M249",WeaponKind::LMG},{"M4","M4",WeaponKind::Assault},{"M500","M500",WeaponKind::Shotgun},
    {"M67Grenade","Frag",WeaponKind::Other},{"MK22","MK22",WeaponKind::Sniper},{"MMGL","MGL-40",WeaponKind::Launcher},
    {"MP43","MP43",WeaponKind::Shotgun},{"MP9","AMP-9",WeaponKind::SMG},{"Molotov","Molotov",WeaponKind::Other},
    {"Monocular","Recon",WeaponKind::Other},{"Mosin","Mosin",WeaponKind::Sniper},
    {"RFB","BMR-308",WeaponKind::Marksman},{"RPG7","RPG-7",WeaponKind::Launcher},{"RangeFinder","Recon",WeaponKind::Other},
    {"SKS","SKS",WeaponKind::Marksman},{"SMG_03","PP-19 Vityaz",WeaponKind::SMG},{"SR_04","AMR 50",WeaponKind::Sniper},
    {"SV98","SV-98",WeaponKind::Sniper},{"SVDM","SVD",WeaponKind::Marksman},{"StimPen","Health",WeaponKind::Other},
    {"SuperBandage","Health",WeaponKind::Other},{"TAR21","T-21",WeaponKind::Assault},{"Vector","Super-45",WeaponKind::SMG},
    {"WEPN_026","M1911",WeaponKind::Pistol},{"WEPN_027","Deagle",WeaponKind::Pistol},{"WEPN_028","MP5",WeaponKind::SMG},
    {"WEPN_029","Galil",WeaponKind::Assault},{"WEPN_030","FAL",WeaponKind::Assault},{"WEPN_031","PP-19 Bizon",WeaponKind::SMG},
    {"WEPN_032","GGX 18",WeaponKind::Pistol},{"WEPN_033","Bushmaster",WeaponKind::Assault},{"WEPN_034","M14",WeaponKind::Marksman},
    {"WEPN_035","Scout TD",WeaponKind::Sniper},{"WEPN_036","EVO-3",WeaponKind::LMG},{"WEPN_037","TCX-SPR",WeaponKind::Assault}
}};
static_assert(std::is_sorted(items.begin(),items.end(),
    [](const ItemEntry& a,const ItemEntry& b){return a.tag<b.tag;}),"held item table must stay sorted");
inline bool StartsWithNoCase(std::string_view text,std::string_view prefix) {
    if(text.size()<prefix.size())return false;
    for(std::size_t i=0;i<prefix.size();++i){
        auto lower=[](char c){return c>='A'&&c<='Z'?char(c-'A'+'a'):c;};
        if(lower(text[i])!=lower(prefix[i]))return false;
    }
    return true;
}
// Strips the item namespace prefix (case-insensitive). False when the tag is
// not an item tag at all; on success tag is left as the item name.
inline bool StripItemPrefix(std::string_view& tag) {
    // Live namespaces: "Id.Item.*" and "ID.Item.*" (both seen 2026-12-12);
    // older builds used "Item.Weapon.*" / "Id.Item.Weapon.*" / "Id.Weapon.*".
    for(std::string_view prefix:{"id.item.weapon.","id.weapon.","item.weapon.","id.item."})
        if(StartsWithNoCase(tag,prefix)){tag.remove_prefix(prefix.size());return true;}
    return false;
}
}
inline HeldItem DescribeItem(std::string_view tag) {
    bool itemTag=Detail::StripItemPrefix(tag);
    // Not an item tag (e.g. a stale HeldItemId offset decoding an unrelated
    // name): no label, so nothing is drawn over the player.
    if(!itemTag)return {};
    if(tag.size()>128)tag=tag.substr(0,128);
    const auto it=std::lower_bound(Detail::items.begin(),Detail::items.end(),tag,
        [](const Detail::ItemEntry& entry,std::string_view name){return entry.tag<name;});
    if(it!=Detail::items.end()&&it->tag==tag)return {std::string(it->label),it->kind,true};
    // Families: "<Family>.<variant>[.<variant>]"; the dot is required.
    auto family=[&](std::string_view name){return tag.size()>name.size()+1&&tag.starts_with(name)&&tag[name.size()]=='.';};
    constexpr std::string_view smoke="SmokeGrenade";
    if(family(smoke)){
        const auto color=tag.substr(smoke.size()+1); // after "SmokeGrenade."
        return {color=="White"||color=="Black"?"Smoke":"Signal nade",WeaponKind::Other,true};
    }
    if(family("IED"))return {"IED",WeaponKind::Other,true};
    if(family("MedKit")||family("Defibrillator")||family("Resuscitator"))return {"Health",WeaponKind::Other,true};
    if(family("BuildTool"))return {"Hammer",WeaponKind::Other,true};
    if(family("RepairTool"))return {"Repair",WeaponKind::Other,true};
    return {std::string(tag),WeaponKind::Other,false};
}
// True only for the frag grenade (item name after the item prefix, exact,
// case-sensitive): smoke, signal, mines, launchers and C4 are not lethal here.
inline bool IsLethalGrenadeTag(std::string_view tag) {
    if(!Detail::StripItemPrefix(tag))return false;
    return tag=="M67Grenade";
}
inline std::string_view WeaponKindName(WeaponKind kind) {
    static constexpr std::string_view names[]{"Other","SMG","Pistol","Sniper","Marksman","Assault","LMG","Shotgun","Launcher"};
    const auto i=static_cast<std::size_t>(kind);
    return i<std::size(names)?names[i]:"Other";
}
// Overlay text for a held item: Type mode swaps a gun's name for its weapon
// type; non-gun items keep their label in both modes.
inline std::string_view HeldItemText(const std::string& label,WeaponKind kind,bool typeMode) {
    return typeMode&&kind!=WeaponKind::Other?WeaponKindName(kind):std::string_view(label);
}
// The result can view the label, so a temporary label would dangle.
std::string_view HeldItemText(std::string&&,WeaponKind,bool)=delete;
// Do not equate purchase history with the currently carried inventory.
inline constexpr bool PlayerValueAvailable=false;
}
