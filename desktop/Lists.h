#pragma once
static void UpdateEditor(HWND hw) {
    std::wstring cur=GetCtlText(hw,IDC_EDIT_RULES);
    g_dirty=cur!=g_lastSaved;
    std::string detail;
    if(!ValidateRules(WideToUtf8(cur),&detail))
        g_ruleProblem=cur.empty()?L"添加应用，或按格式说明输入规则。":Utf8ToWide(detail);
    else g_ruleProblem.clear();
    if(g_readError) g_ruleProblem=L"文件读取失败，请检查权限和 UTF-8 编码。";
    EnableWindow(GetDlgItem(hw,IDC_BTN_RELOAD),!g_preview && g_pipe && !g_dirty && !g_readError);
    RebuildGroups(hw,cur);
    Frame z(hw); RECT r=area(z.p,z.t,z.l,z.b-z.t);InvalidateRect(hw,&r,FALSE);
}
static LRESULT CALLBACK ListProc(HWND hw,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR) {
    if(msg==WM_DRAWITEM) {
        auto &d=*(DRAWITEMSTRUCT*)lp;
        if(d.CtlType==ODT_HEADER){
            wchar_t label[128]={};HDITEMW item={};item.mask=HDI_TEXT;item.pszText=label;item.cchTextMax=128;
            Header_GetItem(d.hwndItem,d.itemID,&item);
            RECT r=d.rcItem; Fill(d.hDC,r,ice);
            bool numeric=GetDlgCtrlID(hw)==IDC_LIST_STATS&&d.itemID;
            InflateRect(&r,-D(5),0);
            Txt(d.hDC,r,label,fSmall,muted,numeric?DT_RIGHT:DT_LEFT);
            return TRUE;
        }
    }
    if(msg==WM_KEYDOWN && (wp==VK_APPS || (wp==VK_F10 && GetKeyState(VK_SHIFT)<0) || wp==VK_RETURN)){
        int index=ListView_GetNextItem(hw,-1,LVNI_SELECTED);
        if(index>=0) {
            HWND parent=GetParent(hw);
            RECT r; ListView_GetItemRect(hw,index,&r,LVIR_BOUNDS); POINT pt={r.left+20,r.bottom};ClientToScreen(hw,&pt);
            if(GetDlgCtrlID(hw)==IDC_LIST_STATS)ShowStatsContextMenu(parent,index,pt);
            else if(wp==VK_RETURN) ApplySearchEntry(parent,index,L"");
            else ShowSearchContextMenu(parent,index,pt);
        }
        return 0;
    }
    if(msg==WM_GETDLGCODE && wp==VK_RETURN)return DLGC_WANTALLKEYS;
    if(msg==WM_PAINT && ListView_GetItemCount(hw)==0){
        LRESULT result=DefSubclassProc(hw,msg,wp,lp);
        RECT r;GetClientRect(hw,&r);r.top+=D(24);
        HDC dc=GetDC(hw);bool stats=GetDlgCtrlID(hw)==IDC_LIST_STATS;
        Txt(dc,r,stats?(g_pipe?(g_filter.empty()?L"等待进程流量":L"没有匹配的进程"):L"尚未连接到服务"):(g_searchBusy?L"正在查找应用…":L"没有匹配的应用"),g_font,muted,DT_CENTER);
        ReleaseDC(hw,dc);return result;
    }
    return DefSubclassProc(hw,msg,wp,lp);
}
static void DrawRow(DRAWITEMSTRUCT &d) {
    HWND list=d.hwndItem;HDC dc=d.hDC;
    if(d.itemID==(UINT)-1)return;
    bool stats=d.CtlID==IDC_LIST_STATS;
    bool total=stats && d.itemID+1==(UINT)ListView_GetItemCount(list);
    bool sel=d.itemState&ODS_SELECTED;
    Fill(dc,d.rcItem,sel?tint:total?ice:snow);
    RECT border=d.rcItem;border.top=border.bottom-1;Fill(dc,border,RGB(235,239,247));
    const COLORREF colors[]={indigo,teal,RGB(62,121,208),RGB(196,121,46)};
    for(int i=0;i<(stats?9:3);++i) {
        RECT col;Header_GetItemRect(ListView_GetHeader(list),i,&col);
        RECT r={d.rcItem.left+col.left+D(5),d.rcItem.top,d.rcItem.left+col.right-D(5),d.rcItem.bottom};
        wchar_t s[1024]={};ListView_GetItemText(list,d.itemID,i,s,1024);
        if(i==0 && !total){
            int y=(r.top+r.bottom-D(16))/2;
            LVITEMW it={};it.iItem=d.itemID;it.mask=LVIF_IMAGE;
            if(!g_preview && ListView_GetItem(list,&it) && it.iImage>=0 && g_statsIcons)
                ImageList_DrawEx(g_statsIcons,it.iImage,dc,r.left,y,D(16),D(16),CLR_NONE,CLR_NONE,ILD_TRANSPARENT);
            else {
                RECT ic={r.left,r.top,r.left+D(18),r.bottom};
                Txt(dc,ic,L"\xE8A9",fGlyph,colors[d.itemID%4],DT_CENTER);
            }
            r.left+=D(24);
        }
        COLORREF c=total||!i?ink:muted;
        if(stats&&!total&&s[0]!=L'0') {if(i==2)c=indigo;if(i==3)c=rose;if(i==6)c=teal;}
        Txt(dc,r,s,total?fMedium:fSmall,c,stats&&i?DT_RIGHT:DT_LEFT);
    }
    if(d.itemState&ODS_FOCUS)DrawFocusRect(dc,&d.rcItem);
}