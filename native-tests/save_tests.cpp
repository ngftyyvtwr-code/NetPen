// The test never starts the desktop UI and uses only a private test pipe.
#include "../desktop/NetPenApp.cpp"
#include <filesystem>
namespace fs=std::filesystem;
int main() {
    const std::wstring token=L"NetPenLocalTest-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    const std::wstring pipe=L"\\\\.\\pipe\\"+token;
    kPipeName=pipe.c_str();
    g_dataDir=fs::absolute(token);
    if(!fs::create_directory(g_dataDir))return 1;
    g_rulesPath=g_dataDir+L"\\rules.txt";
    HWND hwnd=CreateWindowExW(0,L"STATIC",L"",WS_POPUP,0,0,100,100,NULL,NULL,GetModuleHandleW(NULL),NULL);
    if(!hwnd)return 1;
    int failures=0;
    auto check=[&](bool ok,const char* desc){printf("%s %s\n",ok?"PASS":"FAIL",desc); if(!ok)++failures;};
    const std::wstring first=L"# \U0001f680 规则\r\n\"C:\\Work\\new app.exe\" direct\r\napp.exe proxy 1080\r\n";
    std::string msg,read;
    check(SaveRulesText(hwnd,first,&msg)&&msg.find("未连接")!=msg.npos,"No false activation with a disconnected pipe");
    check(ReadFileAll(g_rulesPath,&read)&&read=="# \xF0\x9F\x9A\x80 规则\n\"C:\\Work\\new app.exe\" direct\napp.exe proxy 1080\n","UTF-8 non-BMP round trip, LF normalization and exact order");
    std::string original=read;
    check(!SaveRulesText(hwnd,L"app.exe proxy 0",&msg)&&ReadFileAll(g_rulesPath,&read)&&read==original,"Invalid rule cannot overwrite a valid file");
    for(int i=0;i<2;i++) {
        HANDLE server=CreateNamedPipeW(kPipeName,PIPE_ACCESS_DUPLEX|FILE_FLAG_FIRST_PIPE_INSTANCE,PIPE_TYPE_BYTE|PIPE_REJECT_REMOTE_CLIENTS,1,512,512,0,NULL);
        if(server==INVALID_HANDLE_VALUE)return 2;
        std::string command;
        std::thread receiver([&](){
            BOOL ready=ConnectNamedPipe(server,NULL);
            if(ready || GetLastError()==ERROR_PIPE_CONNECTED){
                char req[64]; DWORD n;
                if(ReadFile(server,req,sizeof(req),&n,NULL))command.assign(req,n);
                const std::string reply=i==0?"ok: reloaded 1 rules\n":"error: test failure\n";
                WriteFile(server,reply.data(),(DWORD)reply.size(),&n,NULL);
                FlushFileBuffers(server);
            }
            DisconnectNamedPipe(server);CloseHandle(server);
        });
        auto next=i==0?L"app.exe block\n":L"app.exe direct\n";
        bool ok=SaveRulesText(hwnd,next,&msg);
        if(msg.find("写入规则文件失败")!=msg.npos) CancelSynchronousIo(receiver.native_handle());
        receiver.join();
        check(command=="reload\n" && ReadFileAll(g_rulesPath,&read)&&read==WideToUtf8(next)&&
             (i==0 ? (ok && msg.find("生效")!=msg.npos) : (!ok && msg.find("热加载失败")!=msg.npos)),
             i==0?"Atomic replacement and local mock reload success":"Replacement retained, reload failure distinguished from save failure");
    }
    // An unresponsive server must not block the desktop UI. A long, valid
    // response must be read across calls, and a silent close is not success.
    for(int t=0;t<3;++t) {
        HANDLE server=CreateNamedPipeW(kPipeName,PIPE_ACCESS_DUPLEX|FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE|PIPE_REJECT_REMOTE_CLIENTS,1,4096,4096,0,NULL);
        if(server==INVALID_HANDLE_VALUE)return 3;
        std::string reply(90000,'z');
        std::thread receiver([&](){
            if(ConnectNamedPipe(server,NULL) || GetLastError()==ERROR_PIPE_CONNECTED) {
                char request[32]; DWORD n;
                if(ReadFile(server,request,sizeof(request),&n,NULL)){
                    if(t==0) Sleep(850);
                    else if(t==1) {
                        WriteFile(server,reply.data(),(DWORD)reply.size(),&n,NULL);
                        FlushFileBuffers(server);
                    }
                }
            }
            DisconnectNamedPipe(server);CloseHandle(server);
        });
        const ULONGLONG start=GetTickCount64();
        std::string out="previous";
        bool ok=RequestRelay(kPipeName,"statsjson",&out,t?1500:140);
        auto elapsed=GetTickCount64()-start;
        receiver.join();
        if(!t)check(!ok && out.empty() && elapsed<700,"A stalled relay read times out before the server closes");
        else if(t==1)check(ok && out==reply,"Read multi-block response from test pipe");
        else check(!ok && out.empty(),"Empty relay response is not success");
    }
    check(ExtractSocks(L"relay.exe --socks5 localhost:7890 --rules example.txt")=="localhost:7890","Legacy unquoted service address");
    check(ExtractSocks(L"\"C:\\Path With Spaces\\relay.exe\" --socks5 \"127.0.0.1:7890\" --socks5-user \"--socks5\" --socks5-pass \"sample\"")=="127.0.0.1:7890","Address quoted by web UI is recognized in desktop UI");
    std::string example="name\\\" with spaces\\";
    const auto command=L"relay.exe --socks5-user "+QuoteArg(example);
    int argc=0;auto argv=CommandLineToArgvW(command.c_str(),&argc);
    check(argv && argc==3 && WideToUtf8(argv[2])==example,"Quoted Windows argument round trip");
    if(argv)LocalFree(argv);
    check(!CheckSocks("127.0.0.1:65536","","",&msg) && !CheckSocks("x:123x","","",&msg) &&
          !CheckSocks("x:7890","","password",&msg) && CheckSocks("x:7890","user","password",&msg),"Address and optional account validation");
    std::string address;
    UINT16 parsedPort = 0;
    check(np_options::Endpoint("[::1]:1080",address,parsedPort) && address=="::1" && parsedPort==1080,
          "IPv6 address is unwrapped before resolution");
    check(!CheckSocks("[]:7890","","",&msg) && !CheckSocks("a:b:7890","","",&msg) &&
          !CheckSocks("someone@host:7890","","",&msg) && CheckSocks("[fe80::1%3]:7890","","",&msg),
          "Check bracketed host and reject invalid addresses");
    check(!CheckSocks("x:7890","user",std::string("pass\0word",9),&msg) &&
          !CheckSocks("x:7890",std::string(256,'x'),"",&msg), "Reject embedded NUL and oversized credentials");
    check(!ValidateRules("a.exe proxy 1abc",&msg) && !ValidateRules("\"   \" direct",&msg) &&
          !ValidateRules("\"app.exe\"direct",&msg) && !ValidateRules("bad\xFF.exe block",&msg),"Reject malformed rules and invalid UTF-8");
    check(ValidateRules("codex.exe proxy 1080\n@default deny\n@ask-timeout 10\n@template codex codex.exe\n@domain codex.exe *.openai.com allow\n",&msg),
          "Accept policy directives in rules file");
    check(!ValidateRules("app.exe proxy 1080\n@default maybe\n",&msg) &&
          !ValidateRules("app.exe proxy 1080\n@ask-timeout 99\n",&msg) &&
          !ValidateRules("app.exe proxy 1080\n@template unknown app.exe\n",&msg) &&
          !ValidateRules("app.exe proxy 1080\n@domain app.exe bad*host allow\n",&msg) &&
          !ValidateRules("app.exe proxy 1080\n@domain app.exe *.openai.com unknown\n",&msg) &&
          !ValidateRules("app.exe proxy 1080\n@other x\n",&msg),"Reject malformed policy directives");
    RuleGroups directiveView=SplitRules(L"app.exe proxy 1080\n@default deny\n@domain app.exe *.openai.com allow\nbroken line\n");
    check(directiveView.rows[0].size()==1 && directiveView.directives==2 && directiveView.invalid==1,
          "Policy directives stay out of grouped rows");
    std::vector<PStat> list;std::string name="a}"+std::string(180,'x')+".exe";
    ParseStatsJson("{\"processes\":[{\"exe\":\""+name+"\",\"tcpPkts\":120,\"upBytes\":4294967297}]}",&list);
    check(list.size()==1 && list[0].exe==Utf8ToWide(name) && list[0].v[6]==4294967297ULL,"Long executable name with closing brace and 64-bit counter");
    auto saved = read;
    const auto rev = np_rules::Revision(true,saved);
    check(rev.size()==64 && np_rules::Revision(false,"")!=np_rules::Revision(true,""),
          "SHA-256 revisions distinguish absent and empty files");
    check(!np_rules::Commit(g_rulesPath,"h.exe direct","missing",&msg) &&
          ReadFileAll(g_rulesPath,&read) && saved==read,"Stale create cannot replace another editor's file");
    {
        np_rules::Guard lease(CreateFileW((g_rulesPath+L".editing").c_str(),GENERIC_WRITE|DELETE,0,NULL,
                  CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE,NULL));
        check(lease.handle!=INVALID_HANDLE_VALUE && !np_rules::Commit(g_rulesPath,"app.exe block",rev,&msg) &&
              ReadFileAll(g_rulesPath,&read) && saved==read,"Concurrent writer cannot bypass the shared file lock");
    }
    check(np_rules::Commit(g_rulesPath,"first.exe direct",rev,&msg) &&
          !np_rules::Commit(g_rulesPath,"second.exe direct",rev,&msg) &&
          ReadFileAll(g_rulesPath,&read) && read=="first.exe direct","Only the first commit with a given revision wins");
    check(fs::remove(g_rulesPath)&&fs::remove(g_dataDir),"No extra files in test directory");
    DestroyWindow(hwnd);
    return failures?1:0;
}
