#pragma once
// Both lists reference physical lines of the editor. Only the selected rule's
// action (or that single line on removal) changes, even with duplicate keys.
static void ShowRulesView(HWND parent,bool grouped) {
    g_grouped=grouped;
    SetDlgItemTextW(parent,MODE_RULES,grouped?L"文本编辑":L"分组视图");
    if(grouped)UpdateEditor(parent);
    Layout(parent,0,0);
    SetFocus(GetDlgItem(parent,grouped?GROUP_PROXY:IDC_EDIT_RULES));
}

static void RebuildGroups(HWND parent,const std::wstring &text) {
    if(!g_grouped || !GetDlgItem(parent,GROUP_BLOCK))return;
    auto board=SplitRules(text);
    for(int j=0;j<2;++j) {
        HWND list=GetDlgItem(parent,GROUP_PROXY+j);
        const bool visible=(GetWindowLongPtrW(list,GWL_STYLE)&WS_VISIBLE)!=0;
        int top=(int)SendMessageW(list,LB_GETTOPINDEX,0,0);
        int old=(int)SendMessageW(list,LB_GETCURSEL,0,0);
        if(visible)SendMessageW(list,WM_SETREDRAW,FALSE,0);
        SendMessageW(list,LB_RESETCONTENT,0,0);
        g_board.rows[j].swap(board.rows[j]);
        for(auto& item:g_board.rows[j]) {
            std::wstring spoken=item.key;
            if(!j)spoken+=L"  端口 "+item.port;
            SendMessageW(list,LB_ADDSTRING,0,(LPARAM)spoken.c_str());
        }
        int count=(int)g_board.rows[j].size();
        if(count) {
            if(old>=0) SendMessageW(list,LB_SETCURSEL,(std::min)(old,count-1),0);
            if(top>0)SendMessageW(list,LB_SETTOPINDEX,(std::min)(top,count-1),0);
        }
        if(visible)SendMessageW(list,WM_SETREDRAW,TRUE,0);
        InvalidateRect(list,NULL,TRUE);
    }
    g_board.direct=board.direct;g_board.invalid=board.invalid;g_board.directives=board.directives;
    if(g_page==HOME)Layout(parent,0,0);
}
struct PortChoice {std::wstring name,port;};
static INT_PTR CALLBACK PortDialog(HWND dlg,UINT msg,WPARAM wp,LPARAM lp) {
    if(msg==WM_INITDIALOG){
        auto* choice=(PortChoice*)lp;
        SetWindowLongPtrW(dlg,DWLP_USER,lp);
        SetDlgItemTextW(dlg,502,choice->name.c_str());
        SetDlgItemTextW(dlg,504,choice->port.c_str());
        SendDlgItemMessageW(dlg,504,EM_SETLIMITTEXT,5,0);
        SetFocus(GetDlgItem(dlg,504));SendDlgItemMessageW(dlg,504,EM_SETSEL,0,-1);
        return FALSE;
    }
    if(msg==WM_COMMAND && LOWORD(wp)==IDOK){
        std::wstring port=GetCtlText(dlg,504);
        if(!ValidPortText(port)) {
            SetDlgItemTextW(dlg,505,L"请输入 1 – 65535");
            MessageBeep(MB_ICONWARNING);SetFocus(GetDlgItem(dlg,504));return TRUE;
        }
        ((PortChoice*)GetWindowLongPtrW(dlg,DWLP_USER))->port=std::to_wstring(_wtoi(port.c_str()));
        EndDialog(dlg,IDOK);return TRUE;
    }
    if((msg==WM_COMMAND && LOWORD(wp)==IDCANCEL)||msg==WM_CLOSE) {EndDialog(dlg,IDCANCEL);return TRUE;}
    return FALSE;
}
enum RowCommand { RC_MENU=1, RC_CHANGE, RC_PORT, RC_DIRECT, RC_SOURCE, RC_DELETE };
static void ActOnRow(HWND list,int index,int command,POINT menuPos) {
    const int j=GetDlgCtrlID(list)-GROUP_PROXY;
    if(j<0||j>1||index<0||index>=(int)g_board.rows[j].size())return;
    const auto item=g_board.rows[j][index];
    HWND parent=GetParent(list);
    HWND editor=GetDlgItem(parent,IDC_EDIT_RULES);
    const auto before=GetCtlText(parent,IDC_EDIT_RULES);
    if(command==RC_MENU) {
        HMENU menu=CreatePopupMenu();if(!menu)return;
        std::wstring title;
        for(auto c:item.key){if(c==L'&')title+=c;title+=c;}
        if(title.size()>84)title=L"…"+title.substr(title.size()-82);
        AppendMenuW(menu,MF_STRING|MF_GRAYED,0,title.c_str());
        AppendMenuW(menu,MF_SEPARATOR,0,NULL);
        AppendMenuW(menu,MF_STRING,RC_CHANGE,j?L"移到「走代理」":L"移到「禁止联网」");
        if(!j)AppendMenuW(menu,MF_STRING,RC_PORT,L"修改代理端口…\tF2");
        AppendMenuW(menu,MF_STRING,RC_DIRECT,L"改为直连");
        AppendMenuW(menu,MF_STRING,RC_SOURCE,L"在文本中定位");
        AppendMenuW(menu,MF_SEPARATOR,0,NULL);
        AppendMenuW(menu,MF_STRING,RC_DELETE,L"移除此条规则\tDel");
        command=(int)TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,menuPos.x,menuPos.y,0,parent,NULL);
        DestroyMenu(menu);
        if(!command)return;
    }
    if(command==RC_SOURCE) {
        ShowRulesView(parent,false);
        SendMessageW(editor,EM_SETSEL,item.start,item.end);
        SendMessageW(editor,EM_SCROLLCARET,0,0);return;
    }
    std::wstring action;
    if(command==RC_DELETE) {
        if(g_board.direct+g_board.rows[0].size()+g_board.rows[1].size()<=1) {
            MessageBoxW(parent,L"服务需要至少一条有效规则。可以将这一条改为直连。",L"分流规则",MB_ICONINFORMATION);return;
        }
    } else if(command==RC_DIRECT) action=L"direct";
    else if(command==RC_CHANGE&&!j)action=L"block";
    else if(command==RC_PORT || (command==RC_CHANGE && j)) {
        auto port=item.port.empty()?GetCtlText(parent,IDC_EDIT_DPORT):item.port;
        PortChoice choice={item.key,port.empty()?L"1080":port};
        if(DialogBoxParamW(GetModuleHandleW(NULL),MAKEINTRESOURCEW(501),parent,PortDialog,(LPARAM)&choice)!=IDOK)return;
        action=L"proxy "+choice.port;
    } else return;
    if(GetCtlText(parent,IDC_EDIT_RULES)!=before) {
        ShowResult(parent,"编辑器内容已有变化，请重新选择应用。",false);return;
    }
    auto patch=ReplacementFor(item,action);
    SendMessageW(editor,EM_SETSEL,patch.start,patch.end);
    SendMessageW(editor,EM_REPLACESEL,TRUE,(LPARAM)patch.body.c_str());
    UpdateEditor(parent);
    if(command==RC_CHANGE) {
        HWND target=GetDlgItem(parent,GROUP_PROXY+1-j);
        const auto& dest=g_board.rows[1-j];
        for(int k=0;k<(int)dest.size();++k) if(dest[k].line==item.line) {
            SendMessageW(target,LB_SETCURSEL,k,0);SetFocus(target);break;
        }
    }
}
static LRESULT CALLBACK GroupProc(HWND list,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR) {
    int j=GetDlgCtrlID(list)-GROUP_PROXY;
    static HWND origin=NULL;
    static int grabbed=-1;
    if(msg==WM_LBUTTONDOWN){
        origin=NULL;grabbed=-1;
        POINT p={(short)LOWORD(lp),(short)HIWORD(lp)};
        auto hit=SendMessageW(list,LB_ITEMFROMPOINT,0,lp);
        int index=LOWORD(hit);
        RECT r{};
        if(!HIWORD(hit) && index<(int)g_board.rows[j].size()){
            SendMessageW(list,LB_GETITEMRECT,index,(LPARAM)&r);
            if(PtInRect(&r,p) && p.x<r.right-D(j?33:91)){origin=list;grabbed=index;}
        }
    }
    if(origin==list && (msg==WM_CAPTURECHANGED || msg==WM_CANCELMODE)) {origin=NULL;grabbed=-1;}
    if(origin==list && (msg==WM_MOUSEMOVE || msg==WM_LBUTTONUP)) {
        HWND parent=GetParent(list);
        POINT p={(short)LOWORD(lp),(short)HIWORD(lp)};
        MapWindowPoints(list,parent,&p,1);
        const bool crossGroup=GroupGeometry{Frame(parent)}.groupAt(p)==1-j;
        if(msg==WM_MOUSEMOVE && (wp&MK_LBUTTON) && crossGroup){
            SetCursor(LoadCursor(NULL,IDC_SIZEALL));
            return 0;
        }
        if(msg==WM_LBUTTONUP) {
            int saved=grabbed;origin=NULL;grabbed=-1;
            if(crossGroup) {
                DefSubclassProc(list,msg,wp,lp);
                ActOnRow(list,saved,RC_CHANGE,POINT{});
                return 0;
            }
        }
    }
    if(msg==WM_GETDLGCODE && (wp==VK_RETURN||wp==VK_DELETE||wp==VK_F2))return DLGC_WANTALLKEYS;
    if(msg==WM_KEYDOWN) {
        int cmd=0;
        if(wp==VK_DELETE)cmd=RC_DELETE;
        if(wp==VK_F2 && j==0)cmd=RC_PORT;
        if(wp==VK_RETURN||wp==VK_APPS||(wp==VK_F10 && GetKeyState(VK_SHIFT)<0))cmd=RC_MENU;
        if(cmd){
            int i=(int)SendMessageW(list,LB_GETCURSEL,0,0);RECT r{};
            if(i>=0){SendMessageW(list,LB_GETITEMRECT,i,(LPARAM)&r);POINT pt={r.left+20,r.bottom};ClientToScreen(list,&pt);ActOnRow(list,i,cmd,pt);}
            return 0;
        }
    }
    if(msg==WM_LBUTTONUP || msg==WM_RBUTTONUP || msg==WM_LBUTTONDBLCLK) {
        POINT pt={(short)LOWORD(lp),(short)HIWORD(lp)};
        auto hit=SendMessageW(list,LB_ITEMFROMPOINT,0,lp);
        int index=LOWORD(hit);
        RECT box;GetClientRect(list,&box);
        if(!HIWORD(hit) && index<(int)g_board.rows[j].size()){
            RECT r={}; SendMessageW(list,LB_GETITEMRECT,index,(LPARAM)&r);
            int cmd=RC_MENU;
            if(!j && pt.x>=box.right-D(91) && pt.x<box.right-D(33) && msg!=WM_RBUTTONUP)cmd=RC_PORT;
            if(PtInRect(&r,pt) && (msg!=WM_LBUTTONUP||pt.x>=box.right-D(33)||cmd==RC_PORT)){
                if(msg==WM_LBUTTONUP)DefSubclassProc(list,msg,wp,lp);
                SendMessageW(list,LB_SETCURSEL,index,0);SetFocus(list);
                ClientToScreen(list,&pt);ActOnRow(list,index,cmd,pt);return 0;
            }
        }
    }
    if(msg==WM_SETCURSOR && LOWORD(lp)==HTCLIENT) {
        POINT pt;GetCursorPos(&pt);ScreenToClient(list,&pt);
        RECT r;GetClientRect(list,&r);
        if(pt.x>=r.right-D(j?33:91)){SetCursor(LoadCursor(NULL,IDC_HAND));return TRUE;}
    }
    if((msg==WM_PRINTCLIENT || msg==WM_PAINT) && g_board.rows[j].empty()) {
        auto result=DefSubclassProc(list,msg,wp,lp);
        HDC dc=msg==WM_PAINT?GetDC(list):(HDC)wp;
        RECT box;GetClientRect(list,&box);Fill(dc,box,snow);
        Txt(dc,box,L"拖入应用或点击「添加」",fSmall,muted,DT_CENTER);
        if(msg==WM_PAINT)ReleaseDC(list,dc);
        return result;
    }
    return DefSubclassProc(list,msg,wp,lp);
}
static void MakeGroupControls(HWND parent,HINSTANCE hi) {
    for(int j=0;j<2;++j){
        HWND list=CreateWindowExW(0,L"LISTBOX",L"",WS_CHILD|WS_TABSTOP|WS_VSCROLL|LBS_HASSTRINGS|
            LBS_NOINTEGRALHEIGHT|LBS_NOTIFY|LBS_OWNERDRAWFIXED,
            0,0,240,100,parent,(HMENU)(INT_PTR)(GROUP_PROXY+j),hi,NULL);
        SendMessageW(list,WM_SETFONT,(WPARAM)g_font,FALSE);
        SetWindowSubclass(list,GroupProc,11,0);
    }
}
static void DrawGroupRow(DRAWITEMSTRUCT& d) {
    const int j=d.CtlID-GROUP_PROXY;
    auto dc=d.hDC;
    bool focus=GetFocus()==d.hwndItem;
    bool selected=(d.itemState&ODS_SELECTED)&&focus;
    Fill(dc,d.rcItem,selected?(j?blockBg:proxyBg):snow);
    if(j<0||j>1||d.itemID>=g_board.rows[j].size())return;
    auto& item=g_board.rows[j][d.itemID];
    int w=Lpx(d.rcItem.right-d.rcItem.left);
    int y=Lpx((d.rcItem.top+d.rcItem.bottom)/2);
    auto key=LowerW(item.name);
    bool realIcon=false;
    if(!g_preview && g_statsIcons && g_exePaths.count(key)) {
        auto it=g_iconIndex.find(key);
        int idx=it==g_iconIndex.end()?ExeIconIndex(item.name,g_exePaths):it->second;
        if(idx>=0)realIcon=ImageList_DrawEx(g_statsIcons,idx,dc,D(12),D(y-9),D(18),D(18),CLR_NONE,CLR_NONE,ILD_TRANSPARENT)!=FALSE;
    }
    if(!realIcon){
        static const COLORREF colors[]={RGB(43,100,188),RGB(5,121,105),RGB(99,69,190),RGB(30,121,155),RGB(128,70,160),RGB(161,84,21)};
        unsigned int hash=0;for(auto ch:key)hash=hash*31+ch;
        std::wstring abbrev;
        for(auto ch:item.name)if((ch>=L'A'&&ch<=L'Z')||(ch>=L'a'&&ch<=L'z')||(ch>=L'0'&&ch<=L'9')|| (ch>0x3000 && ch<0xD800)){
            abbrev+=ch>=L'a'&&ch<=L'z'?ch-L'a'+L'A':ch; break;
        }
        if(abbrev.empty())abbrev=L"•";
        Box(dc,area(11,y-10,20,20),5,colors[hash%6]);
        Label(dc,11,y-11,20,21,abbrev,fSmall,snow,DT_CENTER);
    }
    int stop=w-(j?35:92);
    std::wstring display=item.name;
    if(item.name!=item.key){
        Label(dc,37,y-11,16,22,L"\xE8B7",fGlyph,muted,DT_CENTER);
        Label(dc,58,y-11,stop-58,22,display,fSmall,ink);
    }
    else Label(dc,40,y-11,stop-40,22,display,fSmall,ink);
    if(!j) {
        Box(dc,area(w-86,y-10,50,20),6,selected?snow:proxyBg);
        Label(dc,w-86,y-11,50,21,item.port,fSmall,indigo,DT_CENTER);
    }
    Label(dc,w-31,y-11,25,22,L"\xE712",fGlyph,muted,DT_CENTER);
    if(d.itemID+1<g_board.rows[j].size()) {
        RECT r=d.rcItem;r.top=r.bottom-1;r.left+=D(39);r.right-=D(10);
        Fill(dc,r,RGB(238,241,248));
    }
    if(selected && !(d.itemState&ODS_NOFOCUSRECT)){
        auto r=d.rcItem;r.right=r.left+D(3);Fill(dc,r,j?rose:indigo);
    }
}
