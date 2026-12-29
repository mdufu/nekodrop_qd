// Render the app's own GDI+ drawing code to a PNG and a Windows icon.
#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <string>
#include <stdexcept>
#include <fstream>
#include <filesystem>
#include <vector>
using namespace Gdiplus;
namespace nm::ui {
using C=ARGB;
struct Palette {C accent=0xff0f766e,on=0xffffffff;};
inline void setup(Graphics& g,float scale) {
    g.ScaleTransform(scale,scale);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
}
inline void box(Graphics& g,float x,float y,float w,float h,float r,C fill,C stroke=0) {
    GraphicsPath path;
    const float d=2*r;
    path.AddArc(x,y,d,d,180,90);
    path.AddArc(x+w-d,y,d,d,270,90);
    path.AddArc(x+w-d,y+h-d,d,d,0,90);
    path.AddArc(x,y+h-d,d,d,90,90);
    path.CloseFigure();
    SolidBrush b(fill);
    g.FillPath(&b,&path);
    if(stroke) {Pen p(stroke,1);g.DrawPath(&p,&path);}
}
inline void emblem(Graphics& g,const Palette& t,float x,float y,float size) {
    auto save=g.Save();
    g.TranslateTransform(x,y);g.ScaleTransform(size/64,size/64);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    box(g,0,0,64,64,15,t.accent);
    const bool tiny=size<=24;
    if(size<=16) {
        box(g,8,4,36,52,8,t.on);
        box(g,12,8,28,44,4,t.accent);
        box(g,20,8,12,4,2,t.on);
    } else {
        const float rim=tiny?4.2f:3.6f;
        box(g,10,7,32,50,7,t.on);
        box(g,10+rim,7+rim,32-2*rim,50-2*rim,7-rim,t.accent);
        box(g,21,9,10,5,2.5f,t.on);
        if(!tiny) box(g,21.5f,48.5f,7.5f,2.2f,1.1f,t.on);
    }
    // Cut the phone outline around the pointer, even at small shell sizes.
    const PointF arrow[]={{30,25},{58,38},{46.5f,41},{55,53.5f},
                          {48,58},{39.5f,45.5f},{33,55}};
    Pen gap(t.accent,tiny?8.f:6.f);
    gap.SetLineJoin(LineJoinRound);
    g.DrawPolygon(&gap,arrow,7);
    SolidBrush mint(0xffacfae5);
    g.FillPolygon(&mint,arrow,7);
    g.Restore(save);
}

}
constexpr CLSID PNG{0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0x00,0x00,0xf8,0x1e,0xf3,0x2e}};
static void createIcons() {
    // The ICO directory encodes 256px as zero. Each size has its own drawing.
    constexpr int sizes[]={16,20,24,32,40,48,64,96,128,256};
    std::vector<std::vector<char>> frames;
    for(int size:sizes) {
        Bitmap img(size,size,PixelFormat32bppARGB);
        {
            Graphics g(&img);
            g.Clear(Color(0,0,0,0));
            nm::ui::setup(g,1);
            nm::ui::emblem(g,{},0,0,float(size));
        }
        auto path=size==256 ? std::wstring(L"icon.png") : L"icon-"+std::to_wstring(size)+L".png";
        if(img.Save(path.c_str(),&PNG)!=Ok) throw std::runtime_error("png icon");
        std::ifstream png(std::filesystem::path(path),std::ios::binary);
        frames.emplace_back(std::istreambuf_iterator<char>(png),std::istreambuf_iterator<char>());
        if(frames.back().empty()) throw std::runtime_error("read frame");
    }
    std::ofstream out("mouse.ico",std::ios::binary);
    out.exceptions(std::ios::failbit|std::ios::badbit);
    auto word=[&](WORD v){out.write(reinterpret_cast<const char*>(&v),2);};
    auto dword=[&](DWORD v){out.write(reinterpret_cast<const char*>(&v),4);};
    word(0);word(1);word(WORD(frames.size()));
    DWORD offset=6+16*DWORD(frames.size());
    for(size_t i=0;i<frames.size();++i) {
        auto side=char(sizes[i]&255);
        out.put(side).put(side);
        word(0);word(1);word(32);
        dword(DWORD(frames[i].size()));dword(offset);
        offset+=DWORD(frames[i].size());
    }
    for(auto& data:frames) out.write(data.data(),std::streamsize(data.size()));
    out.close();
}
int main(){
    GdiplusStartupInput init;
    ULONG_PTR token{};
    if (GdiplusStartup(&token,&init,nullptr)!=Ok) return 1;
    createIcons();
    GdiplusShutdown(token);
}
