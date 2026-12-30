namespace bjx {
namespace fs=std::filesystem;
struct Failure {std::wstring message;};
using Transport=json(*)(int,const json&);
json post(int port,const json& body) {
  if(port<1025 || port>10000 || port==g_cfg.http_port) throw Failure{L"请核对北极熊实例端口（1025–10000）"};
  platform::Internet session{WinHttpOpen(L"WeCom-Reception",WINHTTP_ACCESS_TYPE_NO_PROXY,nullptr,nullptr,0)};
  if(!session.h || !WinHttpSetTimeouts(session.h,3000,3000,8000,20000)) throw Failure{L"初始化本机请求失败"};
  platform::Internet conn{WinHttpConnect(session.h,L"127.0.0.1",(INTERNET_PORT)port,0)};
  if(!conn.h) throw Failure{L"无法连接北极熊实例"};
  platform::Internet req{WinHttpOpenRequest(conn.h,L"POST",L"/api",nullptr,nullptr,nullptr,0)};
  DWORD policy=WINHTTP_OPTION_REDIRECT_POLICY_NEVER,status=0,len=sizeof(status);
  auto bytes=body.dump(); DWORD n=(DWORD)bytes.size();
  if(!req.h || !WinHttpSetOption(req.h,WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof(policy)) ||
     !WinHttpSendRequest(req.h,L"Content-Type: application/json; charset=utf-8\r\n",-1,bytes.data(),n,n,0) ||
     !WinHttpReceiveResponse(req.h,nullptr) || !WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&status,&len,nullptr))
    throw Failure{L"未收到响应，请检查实例端口或登录状态"};
  if(status!=200) throw Failure{L"北极熊 HTTP 状态："+std::to_wstring(status)};
  std::string response; char buffer[8192];
  for(;;) {
    DWORD read=0;
    if(!WinHttpReadData(req.h,buffer,sizeof(buffer),&read)) throw Failure{L"读取响应失败"};
    if(!read) break;
    response.append(buffer,read);if(response.size()>4194304) throw Failure{L"响应过大"};
  }
  return json::parse(response);
}
json checked(const json& r) {
  if(!r.is_object()) throw Failure{L"无法确认接口结果"};
  bool known=false;
  for(auto field:{"errno","errcode","code"}) if(r.contains(field)) {
    auto code=number(r,field);
    if(code!=0 && !(strcmp(field,"code")==0 && code==200 && r.value("success",false)))
      throw Failure{L"接口业务码："+std::to_wstring(code)};
    known=true;
  }
  if(r.contains("success")) {if(r["success"]!=true) throw Failure{L"接口返回失败"};known=true;}
  if(!known) throw Failure{L"无法确认接口结果"};
  return r.contains("data")?r.at("data"):json();
}
std::string account(int port,Transport call) {
  auto data=checked(call(port,{{"type",1002}}));
  auto who=id(data,"user_id");if(who.empty()) who=id(data,"wxid");
  if(who.empty() || who.size()>128 || who.find_first_of("\r\n\t")!=who.npos || who.find('\0')!=who.npos) throw Failure{L"无法核对登录账号"};
  return who;
}
struct Group {std::string key,name;};
struct Directory {int port=0;std::string who;std::vector<Group> groups;};
Directory load(int port,Transport call=post) {
  Directory result{port,account(port,call),{}};std::set<std::string> seen;
  for(int page=1;page<=200;++page) {
    auto data=checked(call(port,{{"type",2002},{"page_num",page},{"page_size",50}}));
    auto& list=data.at("list");if(!list.is_array()) throw Failure{L"群列表格式异常"};
    auto start=seen.size();
    for(auto& group:list) {
      auto key=id(group,"chat_room_id");auto name=id(group,"nick_name");
      if(key.empty() || key.size()>256 || key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_@.:-")!=key.npos) continue;
      if(seen.insert(key).second) result.groups.push_back({key,name.empty()?key:name});
    }
    auto pages=number(data,"total_page");
    if(list.empty() || seen.size()==start || (pages>=0?page>=pages:list.size()<50)) break;
  }
  return result;
}
void sendText(const Directory& d,size_t index,const std::string& text,Transport call=post) {
  if(index>=d.groups.size() || text.find_first_not_of(" \t\r\n")==text.npos) throw Failure{L"请选择群并输入正文"};
  if(account(d.port,call)!=d.who) throw Failure{L"登录账号已改变，请刷新群列表"};
  checked(call(d.port,{{"type",3000},{"user_id",d.groups[index].key},{"msg",text}}));
}
std::wstring suffix(const json& m) {
  if(m["msg_type"]=="image") return L".jpg";
  if(m["msg_type"]=="video") return L".mp4";
  auto name=m.value("file_name","");auto dot=name.rfind('.');
  if(dot==name.npos || name.size()-dot>10) return L".bin";
  auto ext=name.substr(dot);for(auto& c:ext) if(c>='A' && c<='Z') c+='a'-'A';
  static const std::set<std::string> safe={".pdf",".txt",".csv",".docx",".xlsx",".pptx",".doc",".xls",".ppt",".zip",".rar",".7z",".jpg",".jpeg",".png",".gif",".mp4",".mp3",".wav",".mov",".webp"};
  return safe.count(ext)?std::wstring(ext.begin(),ext.end()):L".bin";
}
fs::path download(int port,inbox::Item item,Transport call=post,fs::path folder={}) {
  auto& m=*item;auto payload=inbox::attachment(m.at("id").get<uint64_t>());
  if(payload.is_null()) throw Failure{L"附件信息缺失，或消息已移出收件箱"};
  if(account(port,call)!=m.at("account_id")) throw Failure{L"附件账号不匹配，请先在群消息窗口选择正确实例端口"};
  if(payload["type"]==9004 && payload.at("url").get<std::string>().rfind("https://",0)!=0) throw Failure{L"不支持的资源地址"};
  if(folder.empty()) {
    PWSTR base=nullptr;
    if(FAILED(SHGetKnownFolderPath(FOLDERID_Downloads,0,nullptr,&base))) throw Failure{L"无法定位下载目录"};
    folder=fs::path(base)/L"WeCom-Reception";CoTaskMemFree(base);
  }
  fs::create_directories(folder);
  auto token=RandomToken();if(token.empty()) throw Failure{L"无法生成文件名"};
  auto stem=std::string("attachment-")+token.substr(0,16);
  std::wstring label;
  if(m.contains("file_name")) {
    auto name=fs::u8path(m.at("file_name").get<std::string>()).stem().wstring();
    for(auto ch:name) {
      if(label.size()>=48) break;
      if((ch>=L'一' && ch<=L'鿿') || (ch>=L'a' && ch<=L'z') || (ch>=L'A' && ch<=L'Z') || (ch>=L'0' && ch<=L'9') || ch==L'-' || ch==L'_') label+=ch;
    }
  }
  auto partial=folder/(stem+".part");auto final=folder/(std::wstring(stem.begin(),stem.end())+(label.empty()?L"":L"-"+label)+suffix(m));
  if(fs::exists(partial)||fs::exists(final)) throw Failure{L"文件名冲突"};
  payload["save_path"]=partial.u8string();
  checked(call(port,payload));
  auto expected=payload.at("size").get<uint64_t>();
  for(int i=0;i<240 && g_running;++i) {
    std::error_code ec;
    if(fs::file_size(partial,ec)==expected && !ec && MoveFileW(partial.c_str(),final.c_str())) return final;
    Sleep(250);
  }
  throw Failure{L"未确认完整文件，已停止等待。请检查下载目录中的 .part 文件"};
}
} // namespace bjx
