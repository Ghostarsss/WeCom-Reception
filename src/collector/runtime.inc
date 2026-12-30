struct Entry { std::string time, text; bool warning; };
std::mutex logMutex;
std::deque<Entry> history;
std::atomic<int> httpState{0}, activeClients{0};

void Log(const std::string& msg) {
  SYSTEMTIME t{};
  GetLocalTime(&t);
  char stamp[16];
  snprintf(stamp,sizeof(stamp),"%02d:%02d:%02d",t.wHour,t.wMinute,t.wSecond);
  bool warn = false;
  for (const auto* word : {"failed", "bad ", "not found", "失败", "丢弃", "断开", "未检测"})
    if (msg.find(word)!=std::string::npos) warn=true;
  std::lock_guard<std::mutex> lock(logMutex);
  history.push_front({stamp,msg,warn});
  if(history.size()>300) history.pop_back();
  printf("[%s] %s\n",stamp,msg.c_str());
  fflush(stdout);
}

std::string RandomToken() {
  BYTE bytes[24];
  if (BCryptGenRandom(nullptr,bytes,sizeof(bytes),BCRYPT_USE_SYSTEM_PREFERRED_RNG)!=0) return {};
  std::string result;
  constexpr char digits[]="0123456789abcdef";
  for(auto b:bytes) { result+=digits[b>>4]; result+=digits[b&15]; }
  return result;
}
