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
  }
  Gdiplus::GdiplusShutdown(token);
  for(int i=0;i<503;++i){m["msg_id"]=std::to_string(i);json result;inbox::add(m,"local",result);}
  assert(inbox::snapshot().size()==500 && inbox::snapshot().front()->at("msg_id")=="502");
  puts("inbox OK");
}
