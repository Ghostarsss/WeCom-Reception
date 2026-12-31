// Compile as a standalone collector test, with the same libraries as main.cpp.
#define main collector_entry
#include "collector/main.cpp"
#undef main
#include <cassert>
#include <fstream>
int sends=0, expectedOp=0;
json mock(int port,const json& request) {
  assert(port==8989);
  json data;
  int op=request.at("type");
  if(op==1002) data={{"user_id","me"}};
  else if(op==2002) {
    auto page=request.at("page_num").get<int>();
    json nick=page==1?json{{"utf8","测试群"}}:json{{"hex",""}};
    data={{"total_page",2},{"list",json::array({json{{"chat_room_id","R:"+std::to_string(page)},{"nick_name",nick}}})}};
  } else if(op==3000) {
    assert(request.at("user_id")=="R:2" && request.at("msg")=="测试文本");++sends;
  } else {
    assert(op==expectedOp && request.at("aes_key")=="test-only");
    assert(request.contains("url")== (op==9004) && request.contains("cdn_key")== (op!=9004));
    if(op==9001) assert(request.at("img_type")==2);
    std::ofstream file(std::filesystem::u8path(request.at("save_path").get<std::string>()),std::ios::binary);
    file<<"test";
  }
  return {{"errno",0},{"data",data}};
}
int wmain(int argc,wchar_t** argv) {
  if(argc==3 && std::wstring(argv[1])==L"--zip-copy") {
    auto copy=bjx::zipCopy(argv[2]);return copy.empty()?5:0;
  }
  if(argc==2 && std::wstring(argv[1])==L"--check-instance") {
    SetConsoleOutputCP(CP_UTF8);
    int p=bjx::instancePort();printf("candidate=%d\n",p);
    if(!p) return 2;
    try {
      auto d=bjx::load(p);if(d.who.empty() || d.groups.empty()) return 3;
      printf("loaded groups=%zu\n",d.groups.size());return 0;
    } catch(const bjx::Failure& e) {puts(ui::actions::utf8(e.message).c_str());return 4;}
      catch(const json::exception& e) {printf("JSON error %d\n",e.id);return 6;}
  }
  g_cfg.token="local";
  const std::string prefix="POST /api/v1/messages/receive HTTP/1.1\r\nAuthorization: Bearer local\r\n\r\n";
  json m={{"msg_id","1"},{"sender_id","测试"},{"conversation_id","group"},{"conversation_type","group"},{"msg_type","text"},{"content","你好\n第二行"}};
  assert(HandleHttp(prefix+m.dump()).find("\"duplicate\":false")!=std::string::npos);
  assert(HandleHttp(prefix+m.dump()).find("\"duplicate\":true")!=std::string::npos);
  assert(HandleHttp(prefix+"null").find("400")!=std::string::npos);
  assert(HandleHttp("GET /api/v1/messages/history HTTP/1.1\r\n\r\n").find("401")!=std::string::npos);
  assert(HandleHttp("GET /api/v1/messages/history HTTP/1.1\r\nAuthorization: Bearer local\r\n\r\n").find("第二行")!=std::string::npos);
  m["conversation_type"]="direct";m["conversation_id"]="user";m["event"]="message.received";OnHelperEvent(m);
  Gdiplus::GdiplusStartupInput input;ULONG_PTR token=0;Gdiplus::GdiplusStartup(&token,&input,nullptr);
  {
    Gdiplus::Bitmap b(960,680);Gdiplus::Graphics g(&b);ui::page=10;
    for(int i=0;i<3;i++){ui::filter=i;ui::draw(g,960,680);assert(ui::displayed.size()==(i?1:2));}
    assert(ui::displayed.front()->at("conversation_type")=="direct");
    inbox::clear();ui::draw(g,960,680);assert(ui::displayed.empty());
    std::string hook="POST /api/v1/bjx/test/msg HTTP/1.1\r\n\r\n";
    json event={{"type",100},{"msg_type",2},{"msg_id","42"},{"user_id","room"},{"self_user_id","me"},
                {"sender","customer"},{"time_stamp",1792131705000LL},{"content","群聊正文"}};
    assert(HandleHttp(hook+event.dump()).find("404")!=std::string::npos);
    bjx::path="/api/v1/bjx/test/msg";
    for(auto notice:{R"({"success":true,"code":0,"message":"ok","data":{"active":true}})",
                     R"({"sys":"ready"})",R"({"type":"api_call"})"}) {
      assert(HandleHttp(hook+notice).find("\"ignored\":true")!=std::string::npos);
    }
    assert(bjx::rejected==0 && inbox::snapshot().empty());
    assert(HandleHttp(hook+event.dump()).find("\"duplicate\":false")!=std::string::npos);
    assert(HandleHttp(hook+event.dump()).find("\"duplicate\":true")!=std::string::npos);
    ui::filter=1;ui::draw(g,960,680);assert(ui::displayed.size()==1);
    assert(ui::displayed[0]->at("content")=="群聊正文" && ui::displayed[0]->at("timestamp")==1792131705);
    event["sender"]="";event["msg_type"]=14;event["msg_id"]=43;event["content"]={{"aes_key","sensitive"}};
    assert(HandleHttp(hook+event.dump()).find("200")!=std::string::npos);
    ui::filter=2;ui::draw(g,960,680);assert(ui::displayed.size()==1 && ui::displayed[0]->dump().find("sensitive")==std::string::npos);
    assert(HandleHttp(hook+"{\"encrypted\":true}").find("400")!=std::string::npos);
    assert(bjx::received==2 && bjx::rejected==1);inbox::clear();
    event["type"]="100";event["msg_type"]="2";event["time_stamp"]="1792131705000";
    event["content"]="你好";event["is_self_msg"]="1";
    assert(HandleHttp(hook+event.dump()).find("\"duplicate\":false")!=std::string::npos);
    assert(inbox::snapshot().front()->at("is_self")==true);
    event.erase("user_id");assert(HandleHttp(hook+event.dump()).find("400")!=std::string::npos);
    assert(HandleHttp(hook+"not-json").find("400")!=std::string::npos);
    assert(bjx::rejected==3);inbox::clear();
    auto d=bjx::load(8989,mock);assert(d.groups.size()==2);
    assert(d.groups[0].name=="测试群" && d.groups[1].name=="未命名群");
    bjx::sendText(d,1,"测试文本",mock);assert(sends==1);
    d.who="changed";
    try {bjx::sendText(d,0,"禁止发送",mock);assert(false);}catch(const bjx::Failure&){}
    assert(sends==1);
    try {bjx::checked({{"errno",123}});assert(false);}catch(const bjx::Failure&){}
    for(int op:{9001,9002,9003,9004}) {
      expectedOp=op;event["user_id"]="room";event["msg_id"]=op;event["msg_type"]=op==9001?14:op==9002?23:15;
      event["content"]={{"source_type",op==9004?1:2},{"img_type",2},{"size","4"},{"file_name","../危险.exe"},
                        {"aes_key","test-only"},{"cdn_key","test-only"},{"url","https://example.com/test"},{"auth_key","test-only"}};
      assert(HandleHttp(hook+event.dump()).find("\"duplicate\":false")!=std::string::npos);
      auto item=inbox::snapshot().front();assert(item->dump().find("test-only")==std::string::npos);
      auto folder=std::filesystem::absolute("build/check/mock-media");
      auto file=bjx::download(8989,item,mock,folder);
      assert(file.parent_path()==folder && std::filesystem::file_size(file)==4);
      if(op>=9003) assert(file.extension()==L".bin");
      assert(std::filesystem::remove(file));
      ui::draw(g,960,680);
    }
    inbox::clear();assert(inbox::attachments.empty());
  }
  Gdiplus::GdiplusShutdown(token);
  for(int i=0;i<503;++i){m["msg_id"]=std::to_string(i);json result;inbox::add(m,"local",result);}
  assert(inbox::snapshot().size()==500 && inbox::snapshot().front()->at("msg_id")=="502");
  puts("inbox OK");
}
