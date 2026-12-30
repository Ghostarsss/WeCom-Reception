// Only accepts documented, decoded chat events over the loopback HTTP listener.
namespace bjx {
std::mutex pathMutex;
std::string path;
std::atomic<unsigned> received{0}, rejected{0};

// A separate write-only capability. It never grants access to history or sending.
std::string enable() {
  std::lock_guard<std::mutex> lock(pathMutex);
  if(path.empty()) {
    std::wstring target=L"WeComReception/BJX-Callback/"+std::to_wstring(g_cfg.http_port);
    PCREDENTIALW saved=nullptr;
    std::string secret;
    if(CredReadW(target.c_str(),CRED_TYPE_GENERIC,0,&saved)) {
      if(saved->CredentialBlobSize==48) secret.assign((char*)saved->CredentialBlob,48);
      CredFree(saved);
      if(secret.empty() || secret.find_first_not_of("0123456789abcdef")!=std::string::npos) return {};
    } else {
      if(GetLastError()!=ERROR_NOT_FOUND) return {};
      secret=RandomToken();if(secret.size()!=48) return {};
      CREDENTIALW c{};c.Type=CRED_TYPE_GENERIC;c.TargetName=target.data();
      c.CredentialBlob=(BYTE*)secret.data();c.CredentialBlobSize=(DWORD)secret.size();c.Persist=CRED_PERSIST_LOCAL_MACHINE;
      if(!CredWriteW(&c,0)) return {};
    }
    path="/api/v1/bjx/"+secret+"/msg";
  }
  return "http://127.0.0.1:"+std::to_string(g_cfg.http_port)+path;
}
bool enabled() { std::lock_guard<std::mutex> lock(pathMutex);return !path.empty(); }
bool matches(const std::string& headers) {
  std::lock_guard<std::mutex> lock(pathMutex);
  return !path.empty() && headers.rfind("POST "+path+" HTTP/",0)==0;
}
std::string id(const json& e,const char* k) {
  auto v=e.find(k);
  if(v==e.end() || v->is_null()) return {};
  if(v->is_number_integer()) return v->dump();
  return v->get<std::string>();
}
int acceptEvent(const json& e,json& result) {
  if(!e.is_object() || e.value("encrypted",false) || !e.contains("type")) return 400;
  if(e["type"]!=100) {result={{"ignored",true}};return 200;}
  auto account=id(e,"self_user_id"),chat=id(e,"user_id"),sender=id(e,"sender");
  if(account.empty() || !e.contains("msg_type") || !e["msg_type"].is_number_integer()) return 400;
  bool group=!sender.empty();
  bool self=e.contains("is_self_msg") && (e["is_self_msg"]==1 || e["is_self_msg"]==true);
  if(!group) sender=self?account:chat;
  auto ts=e.at("time_stamp").get<int64_t>();
  if(ts>=1000000000000LL) ts/=1000;
  std::string kind,content;
  switch(e["msg_type"].get<int>()) {
    case 2: kind="text";content=e.at("content").get<std::string>();break;
    case 14: kind="image";content="[图片]";break;
    case 15: kind="file";content="[文件]";break;
    case 16: kind="voice";content="[语音]";break;
    case 23: kind="video";content="[视频]";break;
    case 29: kind="gif";content="[动图]";break;
    case 2063: kind="revoke";content="[撤回事件]";break;
    default: kind="other";content="[消息类型 "+e["msg_type"].dump()+"]";
  }
  json m={{"account_id",account},{"msg_id",id(e,"msg_id")},{"conversation_id",chat},
          {"conversation_type",group?"group":"direct"},{"sender_id",sender},{"sender_name",self?"我":""},
          {"timestamp",ts},{"msg_type",kind},{"content",content},{"is_self",self}};
  int status=inbox::add(m,"bjx",result);
  if(status==200 && !result.at("duplicate").get<bool>()) ++received;
  return status;
}
} // namespace bjx
