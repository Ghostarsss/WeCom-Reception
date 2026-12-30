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
int64_t number(const json& e,const char* key) {
  auto v=e.find(key);
  if(v==e.end()) return -1;
  if(v->is_number_integer()) return v->get<int64_t>();
  if(!v->is_string()) return -1;
  const auto& s=v->get_ref<const std::string&>();
  int64_t value=0;
  auto parsed=std::from_chars(s.data(),s.data()+s.size(),value);
  return parsed.ec==std::errc{} && parsed.ptr==s.data()+s.size()?value:-1;
}
int acceptEvent(const json& e,json& result,std::string& reason) {
  if(!e.is_object()) {reason="需要 JSON 对象";return 400;}
  if(e.contains("encrypted") && e["encrypted"]!=false && number(e,"encrypted")!=0 && e["encrypted"]!="false") {
    reason="检测到加密信封，本版本不支持";return 400;
  }
  auto type=number(e,"type");
  if(type!=100) {
    bool api=e.contains("success") && e["success"].is_boolean() && e.contains("code") &&
             e["code"].is_number_integer() && e.contains("message") && e.contains("data");
    if(!e.contains("msg_id") && !e.contains("msg_type") && !e.contains("content") &&
       (api || e.contains("sys") || (e.contains("type") && e["type"]=="api_call") || type>=0)) {
      static std::atomic<bool> noted{false};
      if(!noted.exchange(true)) Log("北极熊：收到非聊天回调，等待聊天消息");
      result={{"ignored",true}};return 200;
    }
    reason="未识别的事件结构或 type";return 400;
  }
  reason="账号、会话或发送人 ID 类型异常";
  auto account=id(e,"self_user_id"),chat=id(e,"user_id"),sender=id(e,"sender");
  if(account.empty()) {reason="缺少 self_user_id";return 400;}
  if(chat.empty()) {reason="缺少 user_id";return 400;}
  auto kindCode=number(e,"msg_type");
  if(kindCode<0) {reason="msg_type 缺失或无效";return 400;}
  bool group=!sender.empty();
  bool self=number(e,"is_self_msg")==1 || (e.contains("is_self_msg") && e["is_self_msg"]==true);
  if(!group) sender=self?account:chat;
  auto ts=number(e,"time_stamp");
  if(ts>=1000000000000LL) ts/=1000;
  if(ts<=0 || ts>32503680000LL) {reason="time_stamp 缺失或无效";return 400;}
  std::string kind,content;
  switch(kindCode) {
    case 2:
      reason="文本 content 缺失或格式异常";
      kind="text";content=e.at("content").get<std::string>();
      if(content.empty()) return 400;
      break;
    case 14: kind="image";content="[图片]";break;
    case 15: kind="file";content="[文件]";break;
    case 16: kind="voice";content="[语音]";break;
    case 23: kind="video";content="[视频]";break;
    case 29: kind="gif";content="[动图]";break;
    case 2063: kind="revoke";content="[撤回事件]";break;
    default: kind="other";content="[消息类型 "+std::to_string(kindCode)+"]";
  }
  reason="msg_id 缺失或无效";
  auto messageId=id(e,"msg_id");if(messageId.empty()) return 400;
  json m={{"account_id",account},{"msg_id",messageId},{"conversation_id",chat},
          {"conversation_type",group?"group":"direct"},{"sender_id",sender},{"sender_name",self?"我":""},
          {"timestamp",ts},{"msg_type",kind},{"content",content},{"is_self",self}};
  if((kindCode==14 || kindCode==15 || kindCode==23) && e.contains("content") && e["content"].is_object()) {
    const auto& data=e["content"];
    if(data.contains("file_name") && data["file_name"].is_string()) {
      auto name=data["file_name"].get<std::string>();
      if(name.size()<=512 && name.find('\0')==std::string::npos) {m["file_name"]=name;m["content"]=content+" "+name;}
    }
    auto size=number(data,"size"),sourceType=number(data,"source_type");
    int op=sourceType==1?9004:kindCode==14?9001:kindCode==23?9002:9003;
    json descriptor={{"type",op},{"size",size}};
    bool valid=size>0 && size<=2147483647 && sourceType>=1 && sourceType<=2;
    auto fields=op==9004?std::vector<std::string>{"aes_key","url","auth_key"}:std::vector<std::string>{"aes_key","cdn_key"};
    for(const auto& k:fields) {
      if(!data.contains(k) || !data[k].is_string() || data[k]=="" || data[k].get_ref<const std::string&>().size()>8192) valid=false;
      else descriptor[k]=data[k];
    }
    if(op==9001) {auto image=number(data,"img_type");valid=valid && image>=1 && image<=3;descriptor["img_type"]=image;}
    if(valid) m["attachment"]=std::move(descriptor);
  }
  reason="字段长度或内容未通过收件箱校验";
  int status=inbox::add(m,"bjx",result);
  if(status==200 && !result.at("duplicate").get<bool>() && ++received==1) Log("北极熊：首条聊天消息已加入收件箱");
  return status;
}
} // namespace bjx
