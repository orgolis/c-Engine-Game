#pragma once
#include <algorithm>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace schizo::ecs {
struct GearTier { std::string name; int armor_slots=0,weapon_slots=0,runic=0,armor_limit=0,weapon_limit=0,reduction=0; };
// A mod: channel (ordinary/runic), what it fits, then one or more `field points` pairs.
// More pairs make a trade-off (`Handling 20 Stability -10`); the first pair names it
// for trigger rules (a runic mod's field is the trait it switches on).
struct GearSocket { std::string id,channel,target,field; int points=0; std::vector<std::pair<std::string,int>> extra; };
struct GearThreshold { std::string set,effect; int pieces=0; bool full=false; };
struct GearGun { float burst_pause=0,shell=0,hold=0,penetration=0,cycle=0,spread=1,recoil=1,poise=0; int discharge=1; };
struct GearRule { std::string trait,flag,condition,action,key; float cooldown=0,value=0; };
struct GearRules {
    std::map<int,int> bag_upgrades;
    std::map<int,GearTier> tiers;
    std::vector<std::pair<int,int>> excludes;
    struct Allow {int wearing,tier,limit;};
    std::vector<Allow> allowances;
    std::vector<GearThreshold> thresholds;
    std::map<std::string,std::vector<std::string>> items;
    std::map<std::string,GearSocket> mods;
    std::map<std::string,GearGun> guns;
    std::map<std::string,std::vector<GearRule>> triggers;
    std::map<std::string,std::pair<std::string,std::string>> descriptions;   // trait -> (shown name, what it does)
};
inline GearRules& gear_rules(){static GearRules rules;return rules;}
inline void load_gear_rules(std::istream& stream) {
    GearRules rules;std::string line;
    while(std::getline(stream,line)) {
        std::istringstream in(line);std::string op,id;if(!(in>>op)||op[0]=='#')continue;
        if(op=="bag_upgrade"){int from,to;if(in>>from>>to && from>0 && to>from)rules.bag_upgrades[from]=to;}
        if(op=="tier"){int n;GearTier t;if(in>>n>>t.name>>t.armor_slots>>t.weapon_slots>>t.runic>>t.armor_limit>>t.weapon_limit>>t.reduction)rules.tiers[n]=t;}
        if(op=="exclude"){int a,b;if(in>>a>>b)rules.excludes.emplace_back(a,b);}
        if(op=="allow"){GearRules::Allow a;if(in>>a.wearing>>a.tier>>a.limit)rules.allowances.push_back(a);}
        if(op=="set"){GearThreshold t;std::string kind;if(in>>t.set>>t.pieces>>kind>>t.effect){t.full=kind=="full";rules.thresholds.push_back(t);}}
        if(op=="gear" && in>>id){auto& traits=rules.items[id];std::string trait;while(in>>trait)traits.push_back(trait);}
        if(op=="socket"){GearSocket s;if(in>>s.id>>s.channel>>s.target>>s.field>>s.points){
            std::string f;int v;while(in>>f>>v)s.extra.emplace_back(f,v);rules.mods[s.id]=s;}}
        // describe <trait> <Shown Name> | <what it does>
        if(op=="describe" && in>>id){std::string rest;std::getline(in,rest);auto bar=rest.find('|');
            auto trim=[](std::string t){t.erase(0,t.find_first_not_of(' '));t.erase(t.find_last_not_of(' ')+1);return t;};
            if(bar!=std::string::npos)rules.descriptions[id]={trim(rest.substr(0,bar)),trim(rest.substr(bar+1))};}
        if(op=="gun" && in>>id){auto& gun=rules.guns[id];std::string mode;in>>mode;
            if(mode=="burst_pause")in>>gun.burst_pause;
            if(mode=="shell")in>>gun.shell;
            if(mode=="penetrate")in>>gun.hold>>gun.penetration>>gun.cycle;
            if(mode=="discharge")in>>gun.discharge>>gun.spread>>gun.recoil>>gun.poise;}
        if(op=="when"){GearRule r;std::string event;
            if(in>>r.trait>>event>>r.flag>>r.condition>>r.cooldown>>r.action>>r.key>>r.value)rules.triggers[event].push_back(r);}
    }
    gear_rules()=std::move(rules);
}
inline const GearTier& gear_tier(int rarity){
    static const GearTier none;auto it=gear_rules().tiers.find(rarity);return it==gear_rules().tiers.end()?none:it->second;
}
inline const GearGun& gear_gun(const std::string& id){
    static const GearGun none;auto it=gear_rules().guns.find(id);return it==gear_rules().guns.end()?none:it->second;
}
/// Every `field points` pair of a mod, the first one included.
// An armor mod with no stat values (`socket id ordinary armor.feet soft_landing 0`) is a behaviour mod:
// worn, it switches its field on as the trait `gear.<field>` instead of changing a stat.
inline bool armor_mod(const GearSocket& s){return s.target=="armor" || s.target.rfind("armor.",0)==0;}
inline bool behaviour_mod(const GearSocket& s){return s.points==0 && s.extra.empty();}
inline std::vector<std::pair<std::string,int>> socket_fields(const GearSocket& s){
    std::vector<std::pair<std::string,int>> all{{s.field,s.points}};all.insert(all.end(),s.extra.begin(),s.extra.end());return all;
}
inline bool named_gear(const std::string& id){return gear_rules().items.count(id)!=0;}
inline std::string rarity_error(const std::map<int,int>& counts,bool armor) {
    auto has=[&](int n){auto it=counts.find(n);return it!=counts.end() && it->second>0;};
    const auto& rules=gear_rules();
    if(armor)for(auto [a,b]:rules.excludes)if(has(a)&&has(b))
        return gear_tier(a).name+" and "+gear_tier(b).name+" armor cannot be worn together.";
    for(auto [n,count]:counts){auto& t=gear_tier(n);int max=armor?t.armor_limit:t.weapon_limit;
        if(armor)for(auto allow:rules.allowances)if(allow.tier==n && has(allow.wearing))max=allow.limit;
        if(max>0 && count>max)return "This loadout allows "+std::to_string(max)+" "+t.name+(armor?" armor piece(s).":" carried weapon(s).");
    }
    return {};
}
} // namespace schizo::ecs
