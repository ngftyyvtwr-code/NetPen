// Native shell for the existing Win32 controls. Coordinates use logical pixels.
// The standard dialog loop, keyboard navigation, editing and list interaction stay native.
#pragma once
#include <objidl.h>
#include <gdiplus.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <atomic>
#pragma comment(lib,"gdiplus.lib")
#pragma comment(lib,"uxtheme.lib")
#pragma comment(lib,"dwmapi.lib")

enum { HOME=301, SETTINGS, LOGS, PROXY, BLOCK, DIRECT, FINDAPP, AUTOSVC, LOGPAUSE, LOGCOPY, FILTER_STATS, REREAD, RULE_HELP };
static bool g_preview=false, g_pipe=false, g_finding=false, g_dirty=false, g_admin=false;
static std::atomic<bool> g_automatic(false);
static int g_page=HOME, g_policy=PROXY, g_hover=0;
static std::wstring g_state=L"正在检查", g_metrics[4]={L"—",L"—",L"—",L"—"}, g_upstream;
static std::wstring g_lastSaved, g_disk, g_filter, g_ruleProblem;
static bool g_logPaused=false;
static bool g_diskExists=false, g_readError=false;
static HFONT fSmall, fMedium, fBrand, fBig, fTitle, fGlyph, fIcon;
static const COLORREF ink=RGB(27,37,63), muted=RGB(85,100,130), indigo=RGB(74,71,218),
    tint=RGB(237,239,255), teal=RGB(5,122,103), mint=RGB(222,248,240), rose=RGB(183,54,69),
    ice=RGB(245,247,252), edge=RGB(219,225,237), snow=RGB(255,255,255);
static int g_scale=96;
static int D(int n) { return MulDiv(n,g_scale,96); }
static int Lpx(int n) { return MulDiv(n,96,g_scale); }
static RECT area(int x,int y,int w,int h) { return {D(x),D(y),D(x+w),D(y+h)}; }
static HFONT Font(int size, int weight=400, const wchar_t *name=L"Microsoft YaHei UI") {
    return CreateFontW(-D(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,name);
}
static void InitFonts() {
    g_font=Font(14); g_mono=Font(15,400,L"Consolas"); fSmall=Font(13);
    fMedium=Font(14,600); fTitle=Font(17,600); fBrand=Font(24,700,L"Segoe UI");
    fBig=Font(26,600,L"Segoe UI"); fGlyph=Font(16,400,L"Segoe MDL2 Assets"); fIcon=Font(20,400,L"Segoe MDL2 Assets");
}
static void Fill(HDC dc, RECT r,COLORREF c) {
    SetDCBrushColor(dc,c); FillRect(dc,&r,(HBRUSH)GetStockObject(DC_BRUSH));
}
static void Box(HDC dc,RECT r,int radius,COLORREF fill,COLORREF outline=CLR_INVALID) {
    using namespace Gdiplus;
    if(r.right-r.left<2 || r.bottom-r.top<2) return;
    if(!radius){Fill(dc,r,fill); return;}
    Graphics g(dc); g.SetSmoothingMode(SmoothingModeAntiAlias);
    GraphicsPath path;
    REAL x=r.left+0.5f,y=r.top+0.5f,w=(REAL)(r.right-r.left-1),h=(REAL)(r.bottom-r.top-1);
    REAL d=(REAL)(std::min)(D(2*radius),(int)(std::min)(h,w));
    path.AddArc(x,y,d,d,180,90);path.AddArc(x+w-d,y,d,d,270,90);
    path.AddArc(x+w-d,y+h-d,d,d,0,90);path.AddArc(x,y+h-d,d,d,90,90);
    path.CloseFigure(); Color c; c.SetFromCOLORREF(fill); SolidBrush b(c);g.FillPath(&b,&path);
    if(outline!=CLR_INVALID) {c.SetFromCOLORREF(outline);Pen pen(c,(REAL)(std::max)(1,D(1)));g.DrawPath(&pen,&path);}
}
static void Txt(HDC dc, RECT r, const std::wstring &s, HFONT font,COLORREF c,UINT how=DT_LEFT) {
    HFONT old=(HFONT)SelectObject(dc,font); SetTextColor(dc,c);SetBkMode(dc,TRANSPARENT);
    DrawTextW(dc,s.c_str(),(int)s.size(),&r,how|DT_NOPREFIX|DT_SINGLELINE|DT_END_ELLIPSIS|DT_VCENTER);
    SelectObject(dc,old);
}
static void Label(HDC dc,int x,int y,int w,int h,const std::wstring &s,HFONT f,COLORREF color,UINT how=DT_LEFT) {
    Txt(dc,area(x,y,w,h),s,f,color,how);
}
struct Frame {
    int w,h,p,l,x,r,t,b,fw,a,sw;
    // Settings share these offsets for both native controls and painted labels.
    int serviceShift, formShift, automationShift;
    Frame(HWND hwnd) {
        RECT c; GetClientRect(hwnd,&c); w=Lpx(c.right); h=Lpx(c.bottom);
        const bool compact = h < 626;
        serviceShift = compact ? -13 : 0;
        formShift = compact ? -26 : 0;
        automationShift = compact ? -42 : 0;
        p=w<1060?14:24; l=(std::clamp)(w*31/100,318,460); x=p+l+16; r=w-p-x;
        t=(h<630?158:182); b=h-54; fw=(std::min)(w-2*p,940); a=(w-fw)/2; sw=(l-40-12)/3;
    }
};
#include "RuleGroups.h"
static void Layout(HWND hw,int,int) {
    if(IsIconic(hw)) return;
    Frame z(hw); int w=z.w,h=z.h,p=z.p,l=z.l,x=z.x,r=z.r,t=z.t,b=z.b,a=z.a,fw=z.fw;
    auto place=[&](int id,bool visible,int X,int Y,int W,int H) {
        HWND c=GetDlgItem(hw,id); if(!c) return;
        RECT rc=area(X,Y,W,H);
        SetWindowPos(c,NULL,rc.left,rc.top,rc.right-rc.left,rc.bottom-rc.top,
            SWP_NOACTIVATE|SWP_NOZORDER|(visible?SWP_SHOWWINDOW:SWP_HIDEWINDOW));
    };
    for(int i=0;i<3;++i)place(HOME+i,true,p+166+i*116,13,108,38);
    bool home=g_page==HOME, settings=g_page==SETTINGS,logs=g_page==LOGS;
    bool board=home&&g_grouped;
    GroupGeometry geo(z);
    for(int i=0;i<3;++i){
        if(g_grouped)place(PROXY+i,board&&g_finding,x+20+i*108,t+107,102,32);
        else place(PROXY+i,home,p+20+(z.sw+6)*i,t+59,z.sw,33);
    }
    if(g_grouped)place(IDC_EDIT_DPORT,home,geo.left+geo.width-117,geo.top[0]+8,48,20);
    else place(IDC_EDIT_DPORT,home,p+l-96,t+108,65,22);
    place(MODE_RULES,home,p+l-111,t+10,94,31);
    place(RULE_HELP,home&&!g_grouped,p+101,t+12,68,28);
    place(IDC_EDIT_RULES,home&&!g_grouped,p+31,t+162,l-62,b-t-264);
    for(int i=0;i<2;++i) {
        const auto list=GetDlgItem(hw,GROUP_PROXY+i);
        const int start=geo.top[i]+geo.head+3;
        int height=D(start+geo.body[i]+1)-D(start);
        int rowHeight=D(geo.row);
        const int count=(int)g_board.rows[i].size();
        if(count && height<rowHeight*count) {
            int capacity=(std::max)(1,height/D(27));
            rowHeight=height/capacity;
            height=capacity*rowHeight;
        }
        if(list){
            SendMessageW(list,LB_SETITEMHEIGHT,0,rowHeight);
            SetWindowPos(list,NULL,D(geo.left+2),D(start),D(geo.width-4),height,
                SWP_NOACTIVATE|SWP_NOZORDER|(board?SWP_SHOWWINDOW:SWP_HIDEWINDOW));
        }
        place(ADD_PROXY+i,board,geo.left+geo.width-61,geo.top[i]+5,55,26);
    }
    int minorButtonWidth=(l-56)*30/100;
    place(REREAD,home,p+20,b-56,minorButtonWidth,36);
    place(IDC_BTN_RELOAD,home,p+28+minorButtonWidth,b-56,minorButtonWidth,36);
    place(IDC_BTN_SAVE,home,p+36+minorButtonWidth*2,b-56,l-56-minorButtonWidth*2,36);
    int span=(std::clamp)(r-335,135,206);
    place(FILTER_STATS,home&&!g_finding,x+r-150-span+33,t+20,span-42,22);
    place(FINDAPP,home,x+r-138,t+14,118,34);
    int ly=t+61;
    place(IDC_LIST_STATS,home&&!g_finding,x+16,ly,r-32,b-ly-40);
    place(IDC_EDIT_SEARCH,home&&g_finding,x+32,ly+7,r-158,23);
    place(IDC_BTN_SEARCH,home&&g_finding,x+r-106,ly,86,36);
    if(g_grouped)place(IDC_LBL_SEARCH,home&&g_finding,x+351,ly+50,r-368,24);
    else place(IDC_LBL_SEARCH,home&&g_finding,x+20,ly+44,r-40,22);
    int delta=g_grouped?13:0;
    place(IDC_LIST_SEARCH,home&&g_finding,x+16,ly+74+delta,r-32,b-ly-114-delta);
    int room=r-32-Lpx(GetSystemMetrics(SM_CXVSCROLL))-2;
    int widths[9]={0,69,64,59,75,54,51,88,88};
    int total=0;
    for(int i=1;i<9;++i) {
        if(room<620) widths[i]-=5;
        if(room>810) widths[i]+= (room-810)/12;
        total+=widths[i];
        ListView_SetColumnWidth(GetDlgItem(hw,IDC_LIST_STATS),i,D(widths[i]));
    }
    ListView_SetColumnWidth(GetDlgItem(hw,IDC_LIST_STATS),0,D((std::max)(142,room-total)));
    HWND app=GetDlgItem(hw,IDC_LIST_SEARCH);
    ListView_SetColumnWidth(app,0,D((room-110)/2)); ListView_SetColumnWidth(app,1,D((room-110)/2));
    ListView_SetColumnWidth(app,2,D(110));
    place(IDC_BTN_START,settings,a+24,151+z.serviceShift,112,36);place(IDC_BTN_STOP,settings,a+146,151+z.serviceShift,112,36);
    place(IDC_BTN_UNINSTALL,settings,a+fw-136,151+z.serviceShift,112,36);place(IDC_BTN_ZYM,settings,a+268,151+z.serviceShift,134,36);
    place(IDC_BTN_NETFIX,settings,a+412,151+z.serviceShift,126,36);
    int field=(fw-218)/3;
    for(int i=0;i<3;++i)place(IDC_EDIT_SOCKS+i,settings,a+36+i*(field+12),297+z.formShift,field-24,22);
    place(IDC_BTN_INSTALL,settings,a+fw-156,290+z.formShift,132,36);
    place(IDC_BTN_ACCEL,settings,a+fw-168,233+z.formShift,144,30);
    place(AUTOSVC,settings,a+24,427+z.automationShift,355,25);
    place(IDC_CHK_AUTOKILLPROXY,settings,a+24,461+z.automationShift,355,25);
    place(IDC_CHK_AUTOSTART,settings,a+24,495+z.automationShift,355,25);
    place(IDC_CHK_AUTOEXT,settings,a+24,529+z.automationShift,355,25);
    place(LOGPAUSE,logs,w-p-249,100,108,34);
    place(LOGCOPY,logs,w-p-130,100,108,34);
    place(IDC_EDIT_LOG,logs,p+25,155,w-2*p-50,b-175);
    InvalidateRect(hw,NULL,FALSE);
}
static std::wstring StateLabel(const std::string &s) {
    if (s=="Running")return L"运行中";
    if (s=="Stopped")return L"已停止";
    if (s=="NotInstalled")return L"未安装";
    if (s=="StartPending")return L"启动中";
    if (s=="StopPending")return L"停止中";
    if (s=="Paused")return L"已暂停";
    return L"状态未知";
}
static void PaintShell(HWND hw,HDC dc) {
    Frame z(hw);int w=z.w,h=z.h,p=z.p,l=z.l,x=z.x,r=z.r,t=z.t,b=z.b,a=z.a,fw=z.fw;
    RECT canvas; GetClientRect(hw,&canvas); Fill(dc,canvas,ice);
    auto line=[&](int X,int Y,int W,int H){Fill(dc,area(X,Y,W,H),edge);};
    auto card=[&](int X,int Y,int W,int H){Box(dc,area(X,Y,W,H),13,snow,edge);};
    auto field=[&](int id,int X,int Y,int W,int H){ Box(dc,area(X,Y,W,H),7,snow,GetFocus()==GetDlgItem(hw,id)?indigo:RGB(203,211,227)); };
    Fill(dc,area(0,0,w,64),snow); line(0,63,w,1);
    DrawIconEx(dc,D(p),D(14),LoadIconW(GetModuleHandle(NULL),MAKEINTRESOURCE(1)),D(36),D(36),0,NULL,DI_NORMAL);
    Label(dc,p+46,12,98,38,L"NetPen",fBrand,ink);
    line(p+146,21,1,22);
    bool ok=g_state==L"运行中" && g_pipe;
    int sx=w-p-148;
    Box(dc,area(sx,17,148,30),15,g_preview?tint:(ok?mint:RGB(255,242,224)));
    COLORREF c=g_preview?indigo:(ok?teal:RGB(156,85,13));
    Box(dc,area(sx+14,28,8,8),4,c);
    Label(dc,sx+32,17,110,30,g_preview?L"离线预览模式":L"服务"+g_state,fMedium,c);
    if(!g_preview)Label(dc,sx-139,16,124,32,g_pipe?L"控制管道已连接":L"控制管道未连接",fSmall,muted,DT_RIGHT);
    if(g_page==HOME) {
        const wchar_t* labels[]={L"进程数",L"活动连接",L"累计上行",L"累计下行"};
        const wchar_t* glyphs[]={L"\xECAA",L"\xE9D9",L"\xE74A",L"\xE74B"};
        COLORREF bg[]={tint,mint,RGB(225,242,255),RGB(255,241,224)};
        COLORREF fg[]={indigo,teal,RGB(27,111,191),RGB(193,103,23)};
        for(int i=0;i<4;++i) {
            int X=p+(w-2*p+14)*i/4, W=p+(w-2*p+14)*(i+1)/4-X-14,H=t-98, Y=81+(H-42)/2;
            card(X,81,W,H); Box(dc,area(X+18,Y,42,42),11,bg[i]);
            Label(dc,X+18,Y,42,42,glyphs[i],fIcon,fg[i],DT_CENTER);
            Label(dc,X+75,Y-7,W-82,20,labels[i],fSmall,muted);
            Label(dc,X+74,Y+11,W-80,34,g_metrics[i],fBig,ink);
        }
        card(p,t,l,b-t); card(x,t,r,b-t);
        Label(dc,p+20,t+11,110,37,L"分流规则",fTitle,ink);
        if(g_grouped) {
            if(g_dirty)Label(dc,p+104,t+10,l-217,33,L"未保存",fSmall,indigo);
            DrawSections(hw,dc,z);
        } else {
            Label(dc,p+20,t+102,l-166,34,L"拖入应用自动保存",fSmall,muted);
            Label(dc,p+l-143,t+102,37,34,L"端口",fSmall,muted);
            field(IDC_EDIT_DPORT,p+l-105,t+103,85,32);
            field(IDC_EDIT_RULES,p+20,t+150,l-40,b-t-241);
            Label(dc,p+20,b-89,l-40,26,g_ruleProblem.empty()?L"自身优先，可继承上级规则。":g_ruleProblem,fSmall,g_ruleProblem.empty()?muted:rose);
        }
        Label(dc,x+20,t+11,126,39,g_finding?L"查找应用":L"进程流量",fTitle,ink);
        if(!g_finding) {
            int span=(std::clamp)(r-335,135,206), fx=x+r-150-span;
            if(r>550)Label(dc,x+110,t+14,fx-x-114,34,g_preview?L"示例数据":L"每 2 秒刷新",fSmall,muted);
            field(FILTER_STATS,fx,t+14,span,34);
            Label(dc,fx+8,t+14,21,34,L"\xE721",fGlyph,muted,DT_CENTER);
        } else field(IDC_EDIT_SEARCH,x+20,t+61,r-136,36);
        Label(dc,x+20,b-38,r-40,29,g_finding?L"双击添加应用，右键可选其他策略":(g_pipe?(g_filter.empty()?L"右键进程可添加或移除规则":L"表格合计仅包含筛选结果，顶部显示全部进程。"):L"管道未连接，请在服务设置中检查运行状态"),fSmall,muted);
    } else if(g_page==SETTINGS) {
        card(a,84+z.serviceShift/2,fw,124+z.serviceShift);
        Label(dc,a+24,97+z.serviceShift,fw-48,38,L"服务管理",fTitle,ink);
        Label(dc,a+137,97+z.serviceShift,fw-164,38,g_preview?L"预览期间无法操作服务":(g_admin?L"NetPenRelay  ·  "+g_state:L"请以管理员身份运行以管理服务"),fSmall,muted);
        card(a,222+z.formShift,fw,153+z.formShift/2);
        Label(dc,a+24,231+z.formShift,fw-196,34,L"上游代理",fTitle,ink);
        const wchar_t *names[]={L"SOCKS5 地址",L"用户名（选填）",L"密码（选填）"};
        int width=(fw-218)/3;
        for(int i=0;i<3;++i) {
            int X=a+24+i*(width+12);
            Label(dc,X,263+z.formShift,width,24,names[i],fSmall,muted);field(IDC_EDIT_SOCKS+i,X,290+z.formShift,width,36);
        }
        Label(dc,a+24,334+z.formShift+z.formShift/4,fw-48,27,L"更新会重启服务。填写的账号和密码会以明文保存在服务启动参数中。",fSmall,muted);
        card(a,389+z.automationShift,fw,174);
        Label(dc,a+24,394+z.automationShift,fw-48,32,L"自动操作",fTitle,ink);
        Label(dc,a+390,424+z.automationShift,fw-414,28,L"可能启动或重启加速器及服务，仅本次运行有效。",fSmall,muted);
        Label(dc,a+390,458+z.automationShift,fw-414,28,L"系统设置更改后不会在退出时还原。",fSmall,muted);
        Label(dc,a+390,492+z.automationShift,fw-414,28,L"开机自启动写入当前用户启动项，不弹管理员提示。",fSmall,muted);
        Label(dc,a+390,526+z.automationShift,fw-414,28,L"会写入本地允许列表，重启浏览器后需手动启用。",fSmall,muted);
        if (h >= 646) Label(dc,a+4,573,fw-8,30,g_preview?L"预览模式不会连接服务或更改系统设置。":L"规则文件   "+g_rulesPath,fSmall,muted);
    } else {
        card(p,82,w-2*p,b-82);Label(dc,p+24,92,114,45,L"运行日志",fTitle,ink);
        Label(dc,p+130,92,w-2*p-404,45,g_preview?L"示例日志":L"最近 200 行    "+g_logPath,fSmall,muted);
        line(p+24,143,w-2*p-48,1);
    }
    line(0,h-38,w,1);Fill(dc,area(0,h-37,w,37),snow);
    std::wstring status=g_preview?L"预览使用模拟数据，所有修改仅在本次预览中保留。":g_autoNote;
    if(status.empty() && g_page==SETTINGS && h<646)status=L"规则文件   "+g_rulesPath;
    if(status.empty()) status=g_pipe?L"关闭桌面端后，服务将阻断命中代理规则的应用。":L"在「服务设置」中安装或启动 NetPenRelay。";
    Label(dc,p,h-37,w-2*p-177,37,status,fSmall,muted);
    Label(dc,w-p-178,h-37,178,37,g_preview?L"未连接真实服务":(g_admin?L"管理员模式":L"普通用户模式"),fSmall,muted,DT_RIGHT);
}
static LRESULT CALLBACK HoverProc(HWND hw,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR) {
    if(msg==WM_MOUSEMOVE && g_hover!=GetDlgCtrlID(hw)) {
        g_hover=GetDlgCtrlID(hw); TRACKMOUSEEVENT tr={sizeof(tr),TME_LEAVE,hw,0}; TrackMouseEvent(&tr); InvalidateRect(hw,NULL,FALSE);
    }
    if(msg==WM_MOUSELEAVE) {if(g_hover==GetDlgCtrlID(hw)) g_hover=0;InvalidateRect(hw,NULL,FALSE);}
    if(msg==WM_SETCURSOR && LOWORD(lp)==HTCLIENT){SetCursor(LoadCursor(NULL,IDC_HAND));return TRUE;}
    return DefSubclassProc(hw,msg,wp,lp);
}
static void DrawButton(DRAWITEMSTRUCT &d) {
    int id=d.CtlID;bool nav=id>=HOME&&id<=LOGS,policy=id>=PROXY&&id<=DIRECT;
    bool selected=id==g_page || id==g_policy;
    bool primary=id==IDC_BTN_SAVE || id==IDC_BTN_INSTALL || id==IDC_BTN_SEARCH || id==IDC_BTN_START;
    bool hover=g_hover==id || d.itemState&ODS_SELECTED;
    COLORREF bg=snow,fg=ink,border=edge;
    if(id==ADD_PROXY||id==ADD_BLOCK) {
        bool block=id==ADD_BLOCK;auto color=block?rose:indigo;
        Fill(d.hDC,d.rcItem,block?blockBg:proxyBg);
        if(hover)Box(d.hDC,d.rcItem,6,snow);
        Txt(d.hDC,d.rcItem,L"＋ 添加",fSmall,color,DT_CENTER);
        if(d.itemState&ODS_FOCUS)DrawFocusRect(d.hDC,&d.rcItem);
        return;
    }
    if(id==MODE_RULES){fg=indigo;bg=hover?tint:snow;border=edge;}
    else if(id==IDC_BTN_ACCEL) {fg=indigo;bg=hover?tint:snow;border=edge;}
    else if(id==IDC_BTN_NETFIX) {fg=teal;bg=hover?mint:snow;border=edge;}
    else if(id==RULE_HELP) {fg=indigo;bg=hover?tint:snow;border=CLR_INVALID;}
    else if(nav||policy||id==FINDAPP) {
        bg=selected?tint:hover?RGB(243,245,254):snow;
        fg=selected||id==FINDAPP?indigo:muted;
        if(policy&&selected) {
            if(id==BLOCK){fg=rose; bg=RGB(255,235,239);}
            if(id==DIRECT){fg=teal;bg=mint;}
        }
        border=nav?CLR_INVALID:policy&&selected?fg:edge;
    } else if(primary) {bg=hover?RGB(56,53,184):indigo;fg=snow;border=CLR_INVALID;}
    else {if(hover)bg=ice;if(id==IDC_BTN_UNINSTALL)fg=rose;}
    if(d.itemState&ODS_DISABLED){bg=ice;fg=RGB(130,141,162);border=edge;}
    Fill(d.hDC,d.rcItem,snow); Box(d.hDC,d.rcItem,8,bg,border);
    wchar_t label[128]={};GetWindowTextW(d.hwndItem,label,128);
    RECT rc=d.rcItem;
    if(id==MODE_RULES) {
        RECT sign=rc;sign.left+=D(6);sign.right=sign.left+D(20);Txt(d.hDC,sign,g_grouped?L"\xE943":L"\xECA5",fGlyph,indigo,DT_CENTER);rc.left+=D(18);
    }
    if(nav || id==FINDAPP || (id==IDC_BTN_SAVE && rc.right-rc.left>=D(121))) {
        const wchar_t* ico= id==HOME?L"\xE80F":id==SETTINGS?L"\xE713":id==LOGS?L"\xE8FD":id==FINDAPP?(g_finding?L"\xE72B":L"\xE710"):L"\xE74E";
        RECT r=rc;r.left+=D(11);r.right=r.left+D(22); Txt(d.hDC,r,ico,fGlyph,fg,DT_CENTER);rc.left+=D(23);
    }
    Txt(d.hDC,rc,label,(id==RULE_HELP||id==MODE_RULES)?fSmall:(selected||primary?fMedium:g_font),fg,DT_CENTER);
    if((d.itemState&ODS_FOCUS)&&!(d.itemState&ODS_NOFOCUSRECT)){RECT r=d.rcItem;InflateRect(&r,-4,-4);DrawFocusRect(d.hDC,&r);}
}

