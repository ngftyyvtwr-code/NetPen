// Rule views and native controls, in-memory preview only.
#include "../desktop/NetPenApp.cpp"
#include <cassert>
static int checks=0;
static void check(bool result,const char *name) {
    ++checks;
    printf("%s %s\n",result?"PASS":"FAIL",name);
    if(!result)exit(1);
}
int main(){
    g_preview=true;
    auto source=std::wstring(L"# proxy 44\r\n\"C:\\Files\\App X.exe\" direct\r\nApp.exe block\r\n"
                             L"\t\"App X.exe\" \t ProXy 12  \r\napp.exe proxy 65535\r\n"
                             L"\"C:\\other\\App.exe\" block\r\napp.exe proxy 80");
    const auto groups=SplitRules(source);
    check(groups.rows[0].size()==3 && groups.rows[1].size()==2 && groups.direct==1 && groups.invalid==0,"Interleaved policies and comments");
    check(groups.rows[0][0].name==L"App X.exe" && groups.rows[0][0].port==L"12" && groups.rows[0][0].line==4,"Quoted process with spaces, tabs, mixed case");
    check(groups.rows[1][1].key==L"C:\\other\\App.exe" && groups.rows[1][1].name==L"App.exe","Display basename but retain full path");
    auto invalid=SplitRules(L"# ========== 禁止联网 ==========\n\nzero.exe proxy 0\nbad.exe proxy 65536\napp.exe pr\n\"a b.exe\"block\nhi.exe direct\n");
    check(invalid.invalid==4 && invalid.direct==1 && invalid.rows[0].empty() && invalid.rows[1].empty(),"Invalid and direct lines do not leak into either group");
    auto bare=SplitRules(L"\uFEFFok.exe proxy 1\nunder.exe BLOCK\n");
    check(bare.rows[0][0].name==L"ok.exe" && bare.rows[1].size()==1,"BOM and LF inputs");
    auto lastDelete=ReplacementFor(groups.rows[0][2],L"");
    check(source.substr(0,lastDelete.start).back()==L'\n' && lastDelete.end==source.size(),"Last line without trailing newline");
    check(SplitRules(L"").rows[0].empty() && SplitRules(L"").rows[1].empty(),"Both empty states");
    auto many=std::wstring();
    for(int i=0;i<1000;++i)many+=L"abc "+std::wstring(i%2?L"block":L"proxy 1080")+L"\r\n";
    auto big=SplitRules(many);
    check(big.rows[0].size()==500 && big.rows[1].size()==500 && big.rows[1].back().line==1000,"Thousand-line projection preserves duplicate occurrences");

    const auto hi=GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX icc={sizeof(icc),ICC_LISTVIEW_CLASSES|ICC_STANDARD_CLASSES};InitCommonControlsEx(&icc);
    Gdiplus::GdiplusStartupInput opts; ULONG_PTR gdip=0;
    Gdiplus::GdiplusStartup(&gdip,&opts,NULL);InitFonts();
    WNDCLASSW wc={};wc.lpfnWndProc=WndProc;wc.hInstance=hi;wc.lpszClassName=L"NetPenGroupTestWindow";
    RegisterClassW(&wc);
    HWND hwnd=CreateWindowW(wc.lpszClassName,L"",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
                -20000,-20000,1250,858,NULL,NULL,hi,NULL);
    check(hwnd && GetDlgItem(hwnd,GROUP_PROXY) && GetDlgItem(hwnd,GROUP_BLOCK),"Native rule panel creation");
    HWND proxy=GetDlgItem(hwnd,GROUP_PROXY),block=GetDlgItem(hwnd,GROUP_BLOCK);
    auto setText=[&](const std::wstring& value) {
        g_lastSaved=value;
        SetDlgItemTextW(hwnd,IDC_EDIT_RULES,value.c_str());UpdateEditor(hwnd);
    };
    setText(source);
    ActOnRow(proxy,1,RC_CHANGE,POINT{});
    std::wstring changed=source;
    changed.replace(changed.find(L"proxy 65535"),11,L"block");
    check(GetCtlText(hwnd,IDC_EDIT_RULES)==changed && g_dirty,"Move exactly one duplicate to blocked without rewriting other lines");
    check(g_board.rows[0].size()==2 && g_board.rows[1].size()==3 && g_board.direct==1,"Counters reflect movement");
    SendDlgItemMessageW(hwnd,IDC_EDIT_RULES,EM_UNDO,0,0);UpdateEditor(hwnd);
    check(GetCtlText(hwnd,IDC_EDIT_RULES)==source && !g_dirty,"Undo a grouped edit restores source verbatim");
    ActOnRow(block,1,RC_DIRECT,POINT{});
    check(g_board.direct==2 && g_board.rows[1].size()==1 && GetCtlText(hwnd,IDC_EDIT_RULES).find(L"\"C:\\other\\App.exe\" direct")!=std::wstring::npos,"Switch full-path rule to direct");
    setText(source);
    ActOnRow(proxy,0,RC_DELETE,POINT{});
    check(GetCtlText(hwnd,IDC_EDIT_RULES)==source.substr(0,groups.rows[0][0].start)+source.substr(groups.rows[0][0].after),"Remove only chosen line including its newline");
    setText(source);
    ActOnRow(block,1,RC_SOURCE,POINT{});
    DWORD a=0,b=0;SendDlgItemMessageW(hwnd,IDC_EDIT_RULES,EM_GETSEL,(WPARAM)&a,(LPARAM)&b);
    check(!g_grouped && source.substr(a,b-a)==L"\"C:\\other\\App.exe\" block","Locate the precise quoted row in raw view");
    ShowRulesView(hwnd,true);
    check(GetCtlText(hwnd,IDC_EDIT_RULES)==source && !g_dirty,"Switch modes without mutating text");
    POINT drop={25,10};
    MapWindowPoints(block,proxy,&drop,1);
    SendMessageW(proxy,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(25,10));
    SendMessageW(proxy,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(drop.x,drop.y));
    SendMessageW(proxy,WM_LBUTTONUP,0,MAKELPARAM(drop.x,drop.y));
    check(g_board.rows[0].size()==2 && g_board.rows[1].size()==3 &&
          GetCtlText(hwnd,IDC_EDIT_RULES).find(L"\"App X.exe\" \t block  ")!=std::wstring::npos,
          "Dragging a row changes only the matching rule and preserves whitespace");
    const std::wstring prefix = L"# 可选规则\r\n@default deny\r\n@domain * *.example.org allow\r\n";
    setText(prefix + L"browser.exe proxy 1080\r\neditor.exe block\r\n");
    check(g_board.directives==2 && g_board.rows[0].size()==1 && g_board.rows[1].size()==1 && g_ruleProblem.empty(),
          "Policy count survives a real list rebuild without adding application rows");
    ActOnRow(proxy,0,RC_CHANGE,POINT{});
    check(g_board.directives==2 && g_board.rows[0].empty() && g_board.rows[1].size()==2 &&
          GetCtlText(hwnd,IDC_EDIT_RULES)==prefix + L"browser.exe block\r\neditor.exe block\r\n",
          "Group move leaves comments and policies intact");
    setText(L"app.exe direct\r\n@ask-timeout 10bad\r\n");
    check(!g_ruleProblem.empty() && !g_dirty && g_board.directives==1,
          "Invalid directives in a freshly loaded file are detected before editing");
    auto special = MergeRuleIntoText(prefix, L"@domain", L"block");
    check(special == prefix + L"\"@domain\" block\r\n" && RemoveExeFromText(special,L"@domain")==prefix,
          "A process whose name starts with @ cannot rewrite a directive");
    setText(many);
    check(!g_board.directives,"Policy count resets on reload");
    SendMessageW(proxy,LB_SETTOPINDEX,77,0);
    check(SendMessageW(proxy,LB_GETTOPINDEX,0,0)==77 && SendMessageW(block,LB_GETTOPINDEX,0,0)==0,"Independent scrolling");
    for(int width:{922,1250,1700}){
        SetWindowPos(hwnd,NULL,-20000,-20000,width,width==922?610:858,SWP_NOACTIVATE|SWP_NOZORDER);
        GroupGeometry geo{Frame(hwnd)};
        bool ok=true;
        for(int j=0;j<2;++j) {
            RECT r;GetWindowRect(j?block:proxy,&r);
            POINT pt={(r.left+r.right)/2,(r.top+r.bottom)/2};ScreenToClient(hwnd,&pt);
            ok=ok && geo.groupAt(pt)==j;
        }
        check(ok,"Correct category drop target across window sizes");
    }
    setText(L"");
    check(SendMessageW(proxy,LB_GETCOUNT,0,0)==0&&SendMessageW(block,LB_GETCOUNT,0,0)==0,"No stale entries after clearing the editor");
    DestroyWindow(hwnd);
    printf("SUMMARY: %d group checks passed\n",checks);
    return 0;
}
