#pragma once
#include "gameplay_loadout.h"

#include <cstdint>

namespace schizo::ecs {
inline bool matches_socket(const GearSocket& mod,const ItemDef& item) {
    if(item.kind==ItemKind::Armor)return mod.target=="armor" || mod.target=="armor."+item.equip_slot;   // armor.<slot>: one slot only
    auto* weapon=find_weapon(item.id);
    return weapon && (mod.target=="weapon" || mod.target==(weapon->melee?"melee":"gun"));
}
inline bool installed_socket(const ItemInstance& item,const std::string& id) {
    return std::any_of(item.affixes.begin(),item.affixes.end(),[&](const RolledAffix& a){return a.name=="@socket" && a.attribute==id;});
}
inline std::string inventory_entry_token(const ItemInstance& item){
    std::vector<uint8_t> bytes;put_item_instance(bytes,item);
    static constexpr char hex[]="0123456789abcdef";
    std::string result;result.reserve(bytes.size()*2);
    for(uint8_t b:bytes){result+=hex[b>>4];result+=hex[b&15];}
    return result;
}
inline std::string gear_action(World& w,Entity e,const std::string& cmd,int index,const std::string& arg){
    if(cmd=="active"){   // open trigger windows and stacks, for a HUD ("tempo x3   chambered")
        auto* m=w.try_get<GearMemory>(e);if(!m)return {};
        const double now=w.registry().ctx().emplace<GearClock>().seconds;std::string r;
        for(const auto& [key,win]:m->windows){
            if(win.until<=now || key.rfind("count.",0)==0)continue;
            r+=(r.empty()?"":"   ")+key+(win.count>1?" x"+std::to_string(win.count):"");
        }
        return r;
    }
    if(cmd=="focus" || cmd=="focus_info"){
        auto* eq=w.try_get<Equipment>(e);if(!eq)return "Equip a set piece to choose a set.";
        auto focus=gear_focus(*eq);if(focus.empty())return "No set pieces equipped.";
        if(cmd=="focus"){
            std::map<std::string,int> sets;
            for(const auto& s:eq->slots)if(auto* d=find_item(s.item.def_id);d && !d->set_id.empty())++sets[d->set_id];
            auto next=sets.upper_bound(focus);eq->focus_set=(next==sets.end()?sets.begin():next)->first;
            recompute_equipment(w,e);focus=eq->focus_set;
        }
        return "Set focus: "+focus;
    }
    auto* inv=w.try_get<Inventory>(e);
    if(cmd=="capacity")return inv?std::to_string(inv->items.size())+" / "+(inv->max_slots?std::to_string(inv->max_slots):"Unlimited"):"";
    if(!inv || index<0 || index>=int(inv->items.size())){
        if(cmd=="token" || cmd=="entry" || cmd=="about" || cmd=="discard" || cmd=="option")return {};
        return "Select equipment in your bag.";
    }
    auto& item=inv->items[index];const auto* d=find_item(item.def_id);
    if(cmd=="token")return inventory_entry_token(item);
    if(cmd=="about")return d?d->description:"";
    if(cmd=="entry")return carried_name(item.def_id)+(item.quantity>1?" (x"+std::to_string(item.quantity)+")":"");
    if(cmd=="discard"){
        if(arg!=inventory_entry_token(item))return "Selection changed. Choose the item again.";
        const std::string name=carried_name(item.def_id);
        inv->items.erase(inv->items.begin()+index);
        return "Deleted "+name+".";
    }
    if(!d || !named_gear(d->id))return cmd=="option"?"":"Select expedition equipment in your bag.";
    const auto& tier=gear_tier(d->rarity);
    const int ordinary=d->kind==ItemKind::Armor?tier.armor_slots:tier.weapon_slots;
    const int runic=d->kind==ItemKind::Weapon?tier.runic:0;
    int used=0,runes=0;
    for(const auto& a:item.affixes)if(a.name=="@socket"){
        auto it=gear_rules().mods.find(a.attribute);if(it!=gear_rules().mods.end())(it->second.channel=="runic"?runes:used)++;
    }
    if(cmd=="details"){
        std::string result=tier.name+" | Ordinary "+std::to_string(used)+"/"+std::to_string(ordinary)+" | Runic "+std::to_string(runes)+"/"+std::to_string(runic);
        if(!d->set_id.empty())result+=" | Set: "+d->set_id;
        for(auto& trait:gear_rules().items.at(d->id))result+=" | "+trait;
        return result;
    }
    // Readable queries for an inspection panel.
    auto describe=[](const GearSocket& m){
        if(behaviour_mod(m))return std::string(m.channel=="runic"?"runic: ":"behaviour: ")+m.field;
        std::string r;for(auto& [f,v]:socket_fields(m))r+=(r.empty()?"":", ")+f+(v>=0?" +":" ")+std::to_string(v);
        return r;
    };
    if(cmd=="tier")return std::to_string(d->rarity);
    if(cmd=="perks"){   // each trait on one line: "Name: what it does" (as described in the rules)
        std::string r;
        for(auto& trait:gear_rules().items.at(d->id)){
            auto it=gear_rules().descriptions.find(trait);
            r+=(r.empty()?"":"\n")+(it==gear_rules().descriptions.end()?trait:it->second.first+": "+it->second.second);
        }
        return r;
    }
    if(cmd=="mods"){   // installed mods and what each does
        std::string r;
        for(const auto& a:item.affixes)if(a.name=="@socket"){auto it=gear_rules().mods.find(a.attribute);
            r+=(r.empty()?"":"   ")+carried_name(a.attribute)+(it!=gear_rules().mods.end()?" ("+describe(it->second)+")":"");}
        return r;
    }
    if(cmd=="mod_effect"){auto it=gear_rules().mods.find(arg);return it==gear_rules().mods.end()?"":describe(it->second);}
    if(cmd=="set"){    // worn pieces of this item's set, and each threshold
        if(d->set_id.empty())return {};
        int worn=0;if(auto* eq=w.try_get<Equipment>(e))for(const auto& s:eq->slots)if(auto* sd=find_item(s.item.def_id);sd && sd->set_id==d->set_id)++worn;
        std::string r=d->set_id+": "+std::to_string(worn)+" worn";
        for(auto& t:gear_rules().thresholds)if(t.set==d->set_id)
            r+="   "+std::to_string(t.pieces)+" pieces: "+t.effect+(worn>=t.pieces?" (active)":"");
        return r;
    }
    if(cmd=="option"){
        std::vector<std::string> options;
        for(auto& [id,mod]:gear_rules().mods)if(matches_socket(mod,*d) && (mod.channel=="runic"?runic:ordinary)>0 &&
            (inventory_count(*inv,id)>0 || installed_socket(item,id)))options.push_back(id);
        unsigned cursor=0;for(char c:arg)if(c>='0' && c<='9')cursor=cursor*10+unsigned(c-'0');
        return options.empty()?"":options[cursor%options.size()];
    }
    auto mod=gear_rules().mods.find(arg);
    if(mod==gear_rules().mods.end() || !matches_socket(mod->second,*d))return "Choose a compatible mod.";
    bool installed=installed_socket(item,arg);
    if(cmd=="label")return std::string(installed?"Remove ":"Install ")+carried_name(arg);
    if(cmd!="install" && cmd!="remove")return {};
    Inventory trial=*inv;auto& piece=trial.items[index];
    if(cmd=="remove"){
        if(!installed)return "Mod is no longer installed.";
        piece.affixes.erase(std::remove_if(piece.affixes.begin(),piece.affixes.end(),[&](const RolledAffix& a){return a.name=="@socket" && a.attribute==arg;}),piece.affixes.end());
        const ItemDef* mod_item=find_item(arg);
        if(inventory_add(trial,ItemInstance{arg,1,mod_item?mod_item->rarity:0,{}}))return "Bag full.";
    }else{
        if(installed)return "Already installed.";
        if((mod->second.channel=="runic"?runes>=runic:used>=ordinary))return "All compatible sockets are occupied.";
        if(inventory_count(trial,arg)<1)return "Mod no longer in bag.";
        piece.affixes.push_back({arg,0,"@socket"});
        inventory_remove(trial,arg,1);
    }
    *inv=std::move(trial);
    return (installed?"Removed ":"Installed ")+carried_name(arg);
}
}
