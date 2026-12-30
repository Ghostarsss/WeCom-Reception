// Compile as a standalone collector test, with the same libraries as main.cpp.
#define main collector_entry
#include "collector/main.cpp"
#undef main
#include <cassert>
int main() {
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
  }
  Gdiplus::GdiplusShutdown(token);
  for(int i=0;i<503;++i){m["msg_id"]=std::to_string(i);json result;inbox::add(m,"local",result);}
  assert(inbox::snapshot().size()==500 && inbox::snapshot().front()->at("msg_id")=="502");
  puts("inbox OK");
}
