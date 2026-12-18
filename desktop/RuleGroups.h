#pragma once
// A grouped view is only a projection. Offsets point back into the unchanged
// editor buffer, including its comments, whitespace and physical line order.
enum { MODE_RULES=320, GROUP_PROXY, GROUP_BLOCK, ADD_PROXY, ADD_BLOCK };
static bool g_grouped=true;
struct RuleItem {
    std::wstring key, name, port;
    size_t start=0, action=0, end=0, after=0;
    int line=0;
};
struct RuleGroups {
    std::vector<RuleItem> rows[2];
    int direct=0, invalid=0, directives=0;
};
static RuleGroups g_board;
static std::wstring AscLower(std::wstring s) {
    for(auto& c:s)if(c>=L'A' && c<=L'Z') c+=L'a'-L'A';
    return s;
}
static bool ValidPortText(const std::wstring &s) {
    return !s.empty() && s.size()<=5 && s.find_first_not_of(L"0123456789")==s.npos &&
           _wtoi(s.c_str())>0 && _wtoi(s.c_str())<=65535;
}
static RuleGroups SplitRules(const std::wstring& text) {
    RuleGroups view;
    int line=0;size_t i=0;
    while(i<text.size()) {
        const size_t first=i;
        auto nl=text.find(L'\n',i);
        size_t end=nl==text.npos?text.size():nl;
        i=nl==text.npos?text.size():nl+1;
        ++line;
        if(end>first && text[end-1]==L'\r')--end;
        auto s=text.substr(first,end-first);
        size_t a=s.find_first_not_of(L" \t",first==0 && !s.empty() && s[0]==0xfeff?1:0);
        if(a==s.npos || s[a]==L'#')continue;
        if(s[a]==L'@'){ ++view.directives; continue; }
        RuleItem item;
        item.start=first; item.after=i;item.line=line;
        size_t stop=s.find_last_not_of(L" \t")+1;
        s.resize(stop);item.end=first+stop;
        size_t split;
        if(s[a]==L'"') {
            split=s.find(L'"',a+1);
            if(split==s.npos){++view.invalid;continue;}
            item.key=s.substr(a+1,split-a-1);++split;
        } else {
            split=s.find_first_of(L" \t",a);
            item.key=s.substr(a,split-a);
        }
        if(split>=s.size() || (s[split]!=L' ' && s[split]!=L'\t') ||
           item.key.find_first_not_of(L" \t")==s.npos || item.key.find(L'"')!=s.npos) {
            ++view.invalid;continue;
        }
        size_t pos=s.find_first_not_of(L" \t",split);
        if(pos==s.npos){++view.invalid;continue;}
        item.action=first+pos;
        auto rest=AscLower(s.substr(pos));
        auto slash=item.key.find_last_of(L"\\/");
        item.name=slash==item.key.npos?item.key:item.key.substr(slash+1);
        if(item.name.empty())item.name=item.key;
        if(rest==L"direct"){++view.direct;continue;}
        if(rest==L"block"){view.rows[1].push_back(item);continue;}
        if(rest.size()>6 && rest.compare(0,5,L"proxy")==0 && (rest[5]==' '||rest[5]=='\t')) {
            size_t port=rest.find_first_not_of(L" \t",5);
            if(port!=rest.npos && ValidPortText(rest.substr(port))) {
                item.port=rest.substr(port);view.rows[0].push_back(item);continue;
            }
        }
        ++view.invalid;
    }
    return view;
}
struct RuleReplacement { size_t start,end; std::wstring body; };
static RuleReplacement ReplacementFor(const RuleItem& item,const std::wstring& action) {
    if(action.empty())return {item.start,item.after,L""};
    return {item.action,item.end,action};
}
static const COLORREF proxyBg=RGB(237,240,255),blockBg=RGB(255,238,241),
                      proxyEdge=RGB(213,220,251),blockEdge=RGB(250,215,221);
struct GroupGeometry {
    int left,width,top[2],row,body[2];
    static constexpr int head=36;
    GroupGeometry(const Frame& z) {
        left=z.p+16;width=z.l-32;
        top[0]=z.t+51;
        int w=(std::max)(88,z.b-87-top[0]-10-2*(head+8));
        int n=(std::max)(1,(int)g_board.rows[0].size()),m=(std::max)(1,(int)g_board.rows[1].size());
        row=(std::clamp)((w-2)/(n+m),27,36);
        int a=(w/2);
        if(n*row+m*row+2<=w) a=n*row+(w-(n+m)*row)/2;
        else if(n*row+1<w/2) a=(std::max)(w/4,n*row+1);
        else if(m*row+1<w/2) a=w-(std::max)(w/4,m*row+1);
        else a=(w/row/2)*row+1;
        int minBody=(std::min)(2*row+1,w/2);
        body[0]=(std::clamp)(a,minBody,w-minBody);body[1]=w-body[0];
        top[1]=top[0]+head+8+body[0]+10;
    }
    int groupAt(POINT point) const {
        for(int j=0;j<2;++j){
            RECT r=area(left,top[j],width,head+8+body[j]);if(PtInRect(&r,point))return j;
        }
        return -1;
    }
};
static void DrawSections(HWND hw,HDC dc,const Frame& z) {
    GroupGeometry geo(z);
    int x=geo.left,w=geo.width;
    for(int j=0;j<2;++j) {
        const int y=geo.top[j], h=geo.head;
        const COLORREF accent=j?rose:indigo,bg=j?blockBg:proxyBg,stroke=j?blockEdge:proxyEdge;
        Box(dc,area(x,y,w,h+8+geo.body[j]),10,snow,stroke);
        Box(dc,area(x+1,y+1,w-2,h-1),9,bg);
        Fill(dc,area(x+1,y+h/2,w-2,h-h/2),bg);
        if(!j)Label(dc,x+10,y,23,h,L"\xE774",fGlyph,accent,DT_CENTER);
        if(j){
            // Circle and diagonal slash render consistently on older Windows builds.
            Gdiplus::Graphics g(dc);g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            Gdiplus::Color c;c.SetFromCOLORREF(rose);Gdiplus::Pen pen(c,(Gdiplus::REAL)(1.7*g_scale/96.0));
            g.DrawEllipse(&pen,D(x+13),D(y+10),D(16),D(16));
            g.DrawLine(&pen,D(x+16),D(y+13),D(x+26),D(y+23));
        }
        Label(dc,x+39,y,73,h,j?L"禁止联网":L"走代理",fMedium,accent);
        const auto count=std::to_wstring(g_board.rows[j].size());
        int cx=x+(j?105:91),cw=14+8*(int)count.size();
        Box(dc,area(cx,y+8,cw,20),10,snow);
        Label(dc,cx,y,cw,h,count,fSmall,accent,DT_CENTER);
        if(!j) {
            if(w>321 || count.size()<3)Label(dc,x+w-192,y,66,h,w>321?L"默认端口":L"端口",fSmall,muted,DT_RIGHT);
            Box(dc,area(x+w-120,y+6,54,24),6,snow,GetFocus()==GetDlgItem(hw,IDC_EDIT_DPORT)?indigo:proxyEdge);
        }
    }
    std::wstring hint;
    if(!g_ruleProblem.empty() && (!g_lastSaved.empty() || g_readError || g_dirty))
        hint=g_ruleProblem;
    else if(g_dirty)hint=g_preview?L"有未保存的更改，仅保留在本次预览。":L"有未保存的更改，点击「保存并应用」。";
    else if(g_board.direct && g_board.directives)
        hint=L"文本中另有 "+std::to_wstring(g_board.direct)+L" 条直连、"+std::to_wstring(g_board.directives)+L" 条域名策略。";
    else if(g_board.direct)
        hint=L"另有 "+std::to_wstring(g_board.direct)+L" 条直连规则，可在文本中查看。";
    else if(g_board.directives)
        hint=L"另有 "+std::to_wstring(g_board.directives)+L" 条域名策略，可在文本中查看。";
    else hint=L"拖动应用换组，点击端口或行末菜单编辑。";
    Label(dc,z.p+19,z.b-88,z.l-38,28,hint,fSmall,!g_ruleProblem.empty()&&(!g_lastSaved.empty()||g_readError||g_dirty)?rose:g_dirty?indigo:muted);
}
