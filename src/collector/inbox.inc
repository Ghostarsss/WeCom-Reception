// Process-local inbox. No automatic forwarding, disk writes or message body logs.
namespace inbox {
using Item=std::shared_ptr<const json>;
std::mutex guard;
std::deque<Item> items;
// Keep short-lived attachment descriptors out of all serializable message fields.
std::map<uint64_t,json> attachments;
json attachment(uint64_t id) {
  std::lock_guard<std::mutex> lock(guard);
  auto it=attachments.find(id);
  return it==attachments.end()?json():it->second;
}
uint64_t sequence=0;

std::deque<Item> snapshot() {
  std::lock_guard<std::mutex> lock(guard);
  return items;
}
void clear() {
  std::lock_guard<std::mutex> lock(guard);
  items.clear();
  attachments.clear();
}
int add(const json& input,const char* source,json& result) {
  if(!input.is_object()) return 400;
  json m=json::object();
  for(auto k:{"account_id","msg_id","conversation_id","conversation_name","conversation_type",
              "sender_id","sender_name","msg_type","content"}) {
    if(input.contains(k) && !input[k].is_string()) return 400;
    auto value=input.value(k,"");
    if(value.size()>(strcmp(k,"content")==0 ? 32768u : 256u) || value.find('\0')!=std::string::npos) return 400;
    m[k]=std::move(value);
  }
  for(auto k:{"msg_id","conversation_id","sender_id","msg_type"}) if(m[k]=="") return 400;
  if(m["conversation_type"]!="group" && m["conversation_type"]!="direct") return 400;
  if(m["msg_type"]=="text" && m["content"]=="") return 400;
  if(input.contains("timestamp") && !input["timestamp"].is_number_integer()) return 400;
  int64_t ts=input.value("timestamp",int64_t(std::time(nullptr)));
  if(ts<=0 || ts>32503680000LL) return 400;
  m["timestamp"]=ts; m["source"]=source;
  if(m["source"]=="bjx") {
    m["is_self"]=input.at("is_self");
    if(input.contains("file_name")) m["file_name"]=input["file_name"];
    if(input.contains("attachment")) m["size"]=input["attachment"]["size"];
  }
  std::lock_guard<std::mutex> lock(guard);
  for(const auto& old:items) {
    if(old->at("account_id")==m["account_id"] && old->at("conversation_id")==m["conversation_id"] && old->at("msg_id")==m["msg_id"]) {
      result={{"id",old->at("id")},{"duplicate",true}};return 200;
    }
  }
  m["id"]=++sequence;
  if(m["source"]=="bjx" && input.contains("attachment")) attachments.emplace(sequence,input["attachment"]);
  items.push_front(std::make_shared<const json>(std::move(m)));
  if(items.size()>500) {attachments.erase(items.back()->at("id").get<uint64_t>());items.pop_back();}
  result={{"id",sequence},{"duplicate",false}};return 200;
}
} // namespace inbox
