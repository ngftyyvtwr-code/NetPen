// Optional compatibility check for a service already running. Only requests "statsjson".
// No heartbeat, service operation, rule write or output of process names and counters.
#include "../desktop/NetPenApp.cpp"
int main(){
    if (GetServiceState()!="Running") {printf("SKIP Service is not running.\n");return 2;}
    std::string response;
    if (!PipeCall("statsjson",&response)) {printf("FAIL Service pipe unavailable\n");return 1;}
    std::vector<PStat> stats;
    ParseStatsJson(response,&stats);
    size_t names=0, pos=0;
    while((pos=response.find("\"exe\"",pos))!=std::string::npos){names++;pos+=5;}
    if(response.find("\"processes\"")==response.npos || response.find(']')==response.npos || names!=stats.size()) {
        printf("FAIL Unexpected statistics format\n");return 1;
    }
    for(const auto& row:stats)if(row.exe.empty()){printf("FAIL Missing process label\n");return 1;}
    if(!stats.empty())for(const char *field:{"tcpPkts","proxiedPkts","blockedPkts","udpDropped","conns","activeConns","upBytes","downBytes"}){
        if(response.find(std::string("\"")+field+"\"")==response.npos) {printf("FAIL Missing counter\n");return 1;}
    }
    printf("PASS Read-only statistics from an existing service, %s\n",stats.empty()?"empty process list":"all eight counter fields found");
    return 0;
}