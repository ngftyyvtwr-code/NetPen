#pragma once
// The relay accepts one line per connection and closes after its response.
// A stalled relay must not leave the desktop waiting on a blocking read or flush.
static bool RequestRelay(const wchar_t *name, const std::string &command,
                         std::string *reply, DWORD timeoutMs) {
    reply->clear();
    const ULONGLONG until=GetTickCount64()+timeoutMs;
    struct Handle {
        HANDLE value;
        explicit Handle(HANDLE h):value(h){}
        Handle(const Handle&)=delete;
        ~Handle(){if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
    };
    HANDLE c=INVALID_HANDLE_VALUE;
    do {
        c=CreateFileW(name,GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_EXISTING,FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,NULL);
        if(c!=INVALID_HANDLE_VALUE) break;
        if(GetLastError()!=ERROR_PIPE_BUSY) return false;
        ULONGLONG now=GetTickCount64();
        if(now>=until || !WaitNamedPipeW(name,(DWORD)(until-now))) return false;
    } while(true);
    Handle pipe(c),event(CreateEventW(NULL,TRUE,FALSE,NULL));
    if(!event.value)return false;
    auto transfer=[&](bool writing, char* buf,DWORD size,DWORD& n)->DWORD {
        OVERLAPPED op={};
        op.hEvent=event.value;
        ResetEvent(op.hEvent);
        n=0;
        if(GetTickCount64()>=until)return ERROR_TIMEOUT;
        const BOOL completed=writing ? WriteFile(c,buf,size,&n,&op) : ReadFile(c,buf,size,&n,&op);
        if(completed)return ERROR_SUCCESS;
        const DWORD e=GetLastError();
        if(e!=ERROR_IO_PENDING)return e;
        ULONGLONG now=GetTickCount64();
        if(now>=until || WaitForSingleObject(op.hEvent,(DWORD)(until-now))!=WAIT_OBJECT_0) {
            CancelIoEx(c,&op);
            // The buffer and OVERLAPPED must outlive any pending operation.
            GetOverlappedResult(c,&op,&n,TRUE);
            return ERROR_TIMEOUT;
        }
        return GetOverlappedResult(c,&op,&n,FALSE)?ERROR_SUCCESS:GetLastError();
    };
    std::string line=command+"\n";
    DWORD written=0;
    if(transfer(true,&line[0],(DWORD)line.size(),written)!=ERROR_SUCCESS || written!=line.size())return false;
    std::string result;
    while(result.size()<8*1024*1024){
        DWORD n=0;
        char buf[8192];
        DWORD error=transfer(false,buf,sizeof(buf),n);
        if(error==ERROR_BROKEN_PIPE || error==ERROR_PIPE_NOT_CONNECTED ||
           (error==ERROR_SUCCESS && !n)) {
            if(result.empty())return false;
            reply->swap(result);
            return true;
        }
        if(error!=ERROR_SUCCESS)return false;
        result.append(buf,n);
    }
    return false;
}