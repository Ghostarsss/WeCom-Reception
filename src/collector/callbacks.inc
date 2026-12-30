std::thread callbackWorker;
std::mutex callbackMutex;
std::condition_variable callbackCv;
std::deque<json> pending;
std::atomic<int> delivery{0};

void EnqueueCallback(json event) {
  if (g_cfg.callback_url.empty()) return;
  std::lock_guard<std::mutex> lock(callbackMutex);
  if(pending.size()>=256) { Log("回调队列已满，丢弃新事件"); delivery=-1; return; }
  pending.push_back(std::move(event));
  callbackCv.notify_one();
}

void CallbackLoop() {
  std::unique_lock<std::mutex> lock(callbackMutex);
  while(g_running) {
    callbackCv.wait(lock,[]{return !g_running || !pending.empty();});
    if(!g_running) break;
    auto event=std::move(pending.front());
    pending.pop_front();
    for(int attempt=0; attempt<3 && g_running; ++attempt) {
      lock.unlock();
      bool ok=false;
      try { ok=PostCallback(event); } catch (...) {}
      lock.lock();
      delivery=ok ? 1 : -1;
      if(ok) break;
      if(attempt==2) Log("回调连续三次失败，已丢弃该事件");
      else {
        Log("回调失败，稍后重试");
        callbackCv.wait_for(lock,std::chrono::seconds(1<<attempt),[]{return !g_running;});
      }
    }
  }
}
