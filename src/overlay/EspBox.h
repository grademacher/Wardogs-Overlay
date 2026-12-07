#pragma once
// ESP box from a skeleton's screen extent. Joint centers miss the top of the
// head and the body's thickness, so the extent is padded (more at the top: the
// head joint sits mid-head). The box then keeps body proportions: at least
// MinWidth of its height (a standing player seen side-on has a narrow
// skeleton) and at least MinHeight of its width (a prone player's joints are
// nearly level). A standing, crouched or prone player gets a box that matches
// what is drawn, instead of one sized from head-to-feet height alone.
#include <algorithm>

namespace Wardogs {
struct ScreenBox {
    float left{},top{},right{},bottom{};
    float Width() const {return right-left;}
    float Height() const {return bottom-top;}
};
inline ScreenBox FitBox(float minX,float minY,float maxX,float maxY){
    constexpr float Pad=.08f,MinWidth=.45f,MinHeight=.25f;
    const float pad=std::max(maxX-minX,maxY-minY)*Pad;
    ScreenBox box{minX-pad,minY-pad*1.5f,maxX+pad,maxY+pad*.5f};
    const float cx=(box.left+box.right)*.5f,cy=(box.top+box.bottom)*.5f;
    if(box.Width()<box.Height()*MinWidth){const float half=box.Height()*MinWidth*.5f;box.left=cx-half;box.right=cx+half;}
    if(box.Height()<box.Width()*MinHeight){const float half=box.Width()*MinHeight*.5f;box.top=cy-half;box.bottom=cy+half;}
    return box;
}
}
