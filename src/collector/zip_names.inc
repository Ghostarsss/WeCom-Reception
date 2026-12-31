// Classic ZIP only. Keep the original intact; change only bit 11 in matching headers.
bool markUtf8(std::vector<BYTE>& b) {
  const size_t size=b.size();if(size<22 || size>128u*1024*1024) return false;
  auto word=[&](size_t i)->uint32_t{return b[i]|(uint32_t(b[i+1])<<8);};
  auto dword=[&](size_t i){return word(i)|(word(i+2)<<16);};
  size_t end=size-22;
  if(dword(end)!=0x06054b50 || dword(end+4) || word(end+20) || word(end+8)!=word(end+10)) return false;
  size_t dir=dword(end+16),pos=dir,count=word(end+10),next=0;
  if(dir>end || dword(end+12)!=end-dir || count==65535) return false;
  std::vector<size_t> changes;
  for(size_t i=0;i<count;++i) {
    if(end-pos<46 || dword(pos)!=0x02014b50 || word(pos+34)) return false;
    size_t local=dword(pos+42),len=word(pos+28),extra=word(pos+30),comment=word(pos+32);
    auto flags=word(pos+8);
    if(!len || pos+46+len+extra+comment>end || local<next || local>dir || dir-local<30 ||
       dword(local)!=0x04034b50 || word(local+6)!=flags || (flags&1) || word(local+26)!=len) return false;
    size_t start=local+30+len+word(local+28);
    if(start>dir || dword(pos+20)>dir-start || memcmp(b.data()+pos+46,b.data()+local+30,len)) return false;
    next=start+dword(pos+20);
    auto name=b.data()+pos+46;
    if(!(flags&0x800) && std::any_of(name,name+len,[](BYTE c){return c>=128;})) {
      if(comment || !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,(const char*)name,(int)len,nullptr,0)) return false;
      changes.push_back(pos+9);changes.push_back(local+7);
    }
    pos+=46+len+extra+comment;
  }
  if(pos!=end || changes.empty()) return false;
  for(auto index:changes) b[index]|=8;
  return true;
}
fs::path zipCopy(const fs::path& file) {
  auto n=fs::file_size(file);if(n<22 || n>128u*1024*1024) return {};
  std::vector<BYTE> bytes(static_cast<size_t>(n));DWORD done=0;
  HANDLE src=CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
  if(src==INVALID_HANDLE_VALUE) return {};
  BOOL ok=ReadFile(src,bytes.data(),(DWORD)n,&done,nullptr);CloseHandle(src);
  if(!ok || done!=n || !markUtf8(bytes)) return {};
  auto copy=file.parent_path()/(file.stem().wstring()+L"-UTF8.zip");
  HANDLE dst=CreateFileW(copy.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
  if(dst==INVALID_HANDLE_VALUE) return {};
  ok=WriteFile(dst,bytes.data(),(DWORD)n,&done,nullptr);CloseHandle(dst);
  if(!ok || done!=n) {DeleteFileW(copy.c_str());return {};}
  return copy;
}
